#include <origo/render/test/FixedWorkFixture.h>
#include <origo/render/test/FrustumReference.h>

#include "AppendInspection.h"
#include "ConsumptionInspection.h"
#include "ConsumptionReference.h"
#include "SceneSessionImpl.h"
#include "SceneShaderTarget.h"
#include "WorkGraphChecks.h"

#include <SceneTestShaders/AppendWork.h>
#include <SceneTestShaders/BuildFixedWork.h>
#include <SceneTestShaders/ClearCompactWork.h>
#include <SceneTestShaders/ClearFixedWork.h>
#include <SceneTestShaders/ClearWorkChecks.h>
#include <SceneTestShaders/ConsumeWork.h>
#include <origo/core/BinaryFile.h>
#include <origo/core/Require.h>
#include <origo/rhi/Device.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <exception>
#include <format>
#include <iostream>
#include <limits>

namespace origo::render::detail
{
    struct SceneSessionTestAccess
    {
        static const auto& Read(const SceneSession& session) { return session.m_Impl->scene; }
        static auto Programs(const SceneSession& session)
        {
            return session.m_Impl->gpu->GetCompactWork().value();
        }

        static auto Submit(SceneSession& session, const SceneViewRequest& request,
                           GeometryWork work)
        {
            return session.m_Impl->SubmitView(request, work);
        }
    };
}

namespace origo::render::test
{
    FrustumInputs CaptureFrustumInputs(const SceneSession& session)
    {
        // Freeze the same FP32 scalars that the next publication serializes, including
        // unchanged records. No references to editable slots survive this call.
        const auto& scene = detail::SceneSessionTestAccess::Read(session);
        FrustumInputs inputs{scene.id, scene.acceptedRevision,      scene.desc.materialMapCapacity,
                             {},       scene.desc.instanceCapacity, {}};
        for (uint32_t slot = 0; slot < scene.instances.size(); ++slot)
        {
            const auto& entry = scene.instances[slot];
            if (!entry.value)
            {
                continue;
            }
            const auto& instance = *entry.value;
            if (!instance.rasterEnabled)
            {
                inputs.disabled.push_back(slot);
                continue;
            }
            const auto& geometry = *scene.geometries[instance.geometry.GetSlot()].value;
            inputs.instances.push_back(
                {{slot, 0, entry.generation, instance.geometry.GetGeneration()},
                 instance.materialMap.base,
                 instance.materialMap.length,
                 instance.objectToWorld,
                 geometry.boundsMin,
                 geometry.boundsMax});
        }
        return inputs;
    }

    namespace
    {
        using namespace std::chrono_literals;
        using core::Require;
        constexpr auto kCompletionTimeout = 5s;
        constexpr auto kWaitSlice = 10ms;
        constexpr uint64_t kItemBytes = 16;
        constexpr uint64_t Nanoseconds(std::chrono::nanoseconds time)
        {
            return static_cast<uint64_t>(time.count());
        }

        bool MatchesProjection(const SceneViewDesc& view, const glm::mat4& actual)
        {
            // Evaluate the reverse-Z clip equations independently for each view matrix column.
            const double scale = 1.0 / std::tan(0.5 * view.verticalFovRadians);
            for (int i = 0; i < 4; ++i)
            {
                const auto column = view.worldToView[i];
                const glm::dvec4 expected{column.x * scale * view.extent.height / view.extent.width,
                                          column.y * scale, double(view.nearPlaneMeters) * column.w,
                                          -column.z};
                for (int row = 0; row < 4; ++row)
                {
                    const double tolerance = 4 * std::numeric_limits<float>::epsilon() *
                                             std::max(1.0, std::abs(expected[row]));
                    if (!(std::abs(actual[i][row] - expected[row]) <= tolerance))
                    {
                        return false;
                    }
                }
            }
            return true;
        }

        bool MatchesLight(const SceneViewDesc& view, const SceneViewDesc& actual)
        {
            const auto& a = view.directionalLight;
            const auto& b = actual.directionalLight;
            return a.has_value() == b.has_value() &&
                   (!a || (a->towardLight == b->towardLight && a->ambient == b->ambient &&
                           a->intensity == b->intensity));
        }
    }

    StatisticsFrame SubmitStatistics(SceneSession& session, const SceneViewDesc& view,
                                     GeometryWorkRequest request,
                                     GeometryWorkObservationStatus expected)
    {
        auto inputs = CaptureFrustumInputs(session);
        uint64_t draws = 0;
        for (const auto& instance : inputs.instances)
        {
            draws += instance.sections;
        }
        auto submitted = session.SubmitView(
            {.view = view, .includeGraphDiagnostics = true, .geometryWork = request});
        const auto& frame = std::get<SceneViewReceipt>(submitted);
        Require(frame.geometryWorkStatus == expected && !frame.publication.observationDiagnostic &&
                    frame.raster.draws == draws && frame.publication.sceneId == inputs.sceneId &&
                    frame.publication.revision == inputs.revision,
                "Statistics changed the direct draws, observation status or scene identity");
        CheckStatisticsGraph(frame, inputs.slots, inputs.maps,
                             request.capacity.value_or(inputs.maps));
        return {std::move(inputs), view, request, frame.publication, frame.raster};
    }

    GeometryWorkStatistics CheckStatisticsResult(const rhi::Queue& queue,
                                                 const StatisticsFrame& frame,
                                                 const GeometryWorkResult& result,
                                                 std::span<const uint32_t> fallbacks)
    {
        const auto& receipt = frame.receipt;
        const auto& inputs = frame.inputs;
        const auto& view = frame.view;
        const auto capacity = frame.request.capacity.value_or(inputs.maps);
        Require(receipt.sceneId == result.publication.sceneId &&
                    receipt.revision == result.publication.revision &&
                    receipt.sequence == result.publication.sequence && queue.Owns(receipt.point) &&
                    queue.Owns(result.publication.point) &&
                    receipt.point.GetValue() == result.publication.point.GetValue() &&
                    result.materialMapCapacity == inputs.maps && result.capacity == capacity &&
                    result.request.inspection == GeometryWorkInspection::Statistics &&
                    result.request.capacity == frame.request.capacity &&
                    result.request.frustumCulling == frame.request.frustumCulling &&
                    result.view.extent == view.extent &&
                    result.view.worldToView == view.worldToView &&
                    result.view.verticalFovRadians == view.verticalFovRadians &&
                    result.view.nearPlaneMeters == view.nearPlaneMeters &&
                    result.view.clearColor == view.clearColor && MatchesLight(view, result.view) &&
                    MatchesProjection(view, result.worldToClip),
                "Statistics identity or frozen camera mismatch");
        if (const auto* failure = std::get_if<SceneSessionError>(&result.value))
        {
            if (const auto* e = std::get_if<GeometryWorkError>(&failure->cause))
            {
                throw std::runtime_error(std::format("Statistics #{}: {}.{} is {} (expected {})",
                                                     receipt.sequence, e->resource, e->field,
                                                     e->actual, e->expected));
            }
            throw std::runtime_error("Statistics readback failed");
        }
        const auto& data = std::get<GeometryWorkData>(result.value);
        Require(data.statistics && !data.fixed && !data.list, "Statistics copied an array");
        const auto& stats = *data.statistics;
        uint32_t passed = 0;
        uint32_t requested = 0;
        for (const auto& instance : inputs.instances)
        {
            const auto planes = EvaluateCorners(instance, result.worldToClip);
            bool outside = false;
            bool inside = true;
            for (size_t i = 0; i < planes.maximum.size(); ++i)
            {
                outside |= planes.maximum[i] < -2 * planes.margin[i];
                inside &= planes.maximum[i] >= 0;
            }
            // Use exact samples here. The reference/list suite separately tests ambiguous choices.
            const bool fallback =
                std::ranges::find(fallbacks, instance.first.instanceSlot) != fallbacks.end();
            Require(!frame.request.frustumCulling || fallback || inside || outside,
                    "Ambiguous instance in an exact statistics case");
            if (!frame.request.frustumCulling || fallback || inside)
            {
                ++passed;
                requested += instance.sections;
            }
        }
        const auto effective = std::min(requested, capacity);
        std::cout << std::format(
            "Statistics scene={} revision={} sequence={} point={} observed={} viewXZ={}/{} cull={} "
            "M/C={}/{} tested/passed={}/{} R/E/D/overflow={}/{}/{}/{} "
            "invalid/items/fallbacks={}/{}/{} draws={} table/geometry/clear={}/{}/{}\n",
            receipt.sceneId, receipt.revision, receipt.sequence, receipt.point.GetValue(),
            stats.observedSequence, view.worldToView[3].x, view.worldToView[3].z,
            frame.request.frustumCulling, inputs.maps, capacity, stats.testedInstances,
            stats.passedInstances, stats.requestedCount, stats.effectiveCount, stats.droppedCount,
            stats.overflow, stats.invalidInputs, stats.invalidWorkItems, stats.numericFallbacks,
            frame.raster.draws, receipt.uploadBytes, frame.raster.geometryUploadBytes,
            frame.raster.geometryClearBytes);
        Require(stats.observedSequence == receipt.sequence &&
                    stats.testedInstances == inputs.instances.size() &&
                    stats.passedInstances == passed && requested <= inputs.maps &&
                    stats.requestedCount == requested && stats.effectiveCount == effective &&
                    stats.droppedCount == requested - effective &&
                    stats.overflow == (requested > capacity ? 1u : 0u) && !stats.invalidInputs &&
                    !stats.invalidWorkItems && stats.numericFallbacks == fallbacks.size(),
                "Statistics disagree with frozen eight-corner reference");
        return stats;
    }

    GeometryWorkStatistics
    FixedWorkFixture::CheckStatistics(SceneSession& session, const SceneViewDesc& view,
                                      GeometryWorkRequest request,
                                      std::span<const uint32_t> fallbacks) const
    {
        const auto frame = SubmitStatistics(session, view, request);
        auto& queue = m_Device.GetGraphicsQueue();
        Require(std::get<rhi::CompletionStatus>(
                    queue.Wait(frame.receipt.point, Nanoseconds(kCompletionTimeout))) ==
                    rhi::CompletionStatus::Completed,
                "Timed out waiting for statistics");
        const auto polled = session.Poll();
        Require(polled.geometryWork.size() == 1 && polled.probes.empty() &&
                    !polled.settlement.diagnostic && !polled.settlement.geometryWorkPending,
                "Expected exactly one statistics delivery");
        return CheckStatisticsResult(queue, frame, polled.geometryWork.front(), fallbacks);
    }

    struct RetainedWorkList
    {
        RetainedWorkList(rhi::BufferDesc description, rhi::OwnedBuffer owned)
            : desc(description), buffer(std::move(owned)), state(buffer.GetHandle())
        {
        }
        rhi::BufferDesc desc;
        rhi::OwnedBuffer buffer;
        rendergraph::ImportedResource state;
    };

    FixedWorkFixture::FixedWorkFixture(rhi::Device& device, const std::filesystem::path& directory)
        : m_Device(device)
    {
        namespace clear = shader::ids::SceneTestShaders::ClearFixedWork;
        namespace build = shader::ids::SceneTestShaders::BuildFixedWork;
        const auto load = [&](const char* file, shader::ShaderIdentity identity, uint64_t variant,
                              uint32_t constantBytes, uint32_t pushBytes,
                              uint32_t threads = SceneAbi::kTableGroupSize)
        {
            const auto bytes =
                std::get<std::vector<std::byte>>(core::ReadBinaryFile(directory / file));
            const auto target = detail::GetSceneShaderTarget(device.GetBindlessInfo()->strategy);
            const auto container =
                std::get<shader::ShaderContainer>(shader::ShaderContainer::Open(bytes));
            const auto entry = std::get<shader::ShaderEntry>(container.FindEntry(
                identity, target.MakeKey(variant, shader::ShaderStage::Compute)));
            Require(entry.threadGroupSize == std::array{threads, 1u, 1u},
                    "Work dispatch must use the planned group size");
            return std::get<rhi::OwnedComputePipeline>(device.CreateComputePipeline(
                {target.DescribeStage(entry, constantBytes, pushBytes), entry.threadGroupSize}));
        };
        m_Clear = load("ClearFixedWork.orsc", {clear::kProgramId, clear::kLayoutSignature},
                       clear::kDefaultVariantId, 0, sizeof(SceneAbi::ClearIndices));
        const auto generate = [&](uint64_t variant)
        {
            return load("BuildFixedWork.orsc", {build::kProgramId, build::kLayoutSignature},
                        variant, sizeof(SceneAbi::SceneViewConstants),
                        sizeof(SceneAbi::FixedWorkIndices));
        };
        m_Build = generate(build::kDefaultVariantId);
        m_Fallbacks = generate(build::kFallbacksVariantId);
        m_TopFirst = generate(build::kTopFirstVariantId);
        namespace reset = shader::ids::SceneTestShaders::ClearCompactWork;
        namespace append = shader::ids::SceneTestShaders::AppendWork;
        const auto clearCompact = [&](uint64_t variant)
        {
            return load("ClearCompactWork.orsc", {reset::kProgramId, reset::kLayoutSignature},
                        variant, 0, sizeof(SceneAbi::ClearCompactIndices));
        };
        m_ClearCompact = clearCompact(reset::kDefaultVariantId);
        m_ClearRecorded = clearCompact(reset::kRecordVariantId);
        m_Preserve = clearCompact(reset::kPreserveVariantId);
        m_Record = load("AppendWork.orsc", {append::kProgramId, append::kLayoutSignature},
                        append::kDefaultVariantId, sizeof(SceneAbi::SceneViewConstants),
                        sizeof(SceneAbi::AppendWorkIndices));
        namespace checks = shader::ids::SceneTestShaders::ClearWorkChecks;
        namespace consume = shader::ids::SceneTestShaders::ConsumeWork;
        const auto clearChecks = [&](uint64_t variant)
        {
            return load("ClearWorkChecks.orsc", {checks::kProgramId, checks::kLayoutSignature},
                        variant, 0, sizeof(SceneAbi::ClearWorkChecksIndices));
        };
        const auto consumer = [&](uint64_t variant)
        {
            return load("ConsumeWork.orsc", {consume::kProgramId, consume::kLayoutSignature},
                        variant, sizeof(SceneAbi::SceneViewConstants),
                        sizeof(SceneAbi::ConsumeWorkIndices));
        };
        m_ClearChecks = clearChecks(checks::kDefaultVariantId);
        m_ClearTracedChecks = clearChecks(checks::kTraceVariantId);
        m_Consume = consumer(consume::kDefaultVariantId);
        m_Trace = consumer(consume::kTraceVariantId);
    }

    void FixedWorkFixture::Run(RenderScene& scene, const SceneShaderArtifacts& shaders,
                               uint64_t geometryBytes, GeometryWorkBudget budget,
                               const std::function<void(SceneSession&)>& check) const
    {
        auto session = std::get<std::unique_ptr<SceneSession>>(
            SceneSession::Create(m_Device, scene, shaders, geometryBytes, budget));
        std::exception_ptr failure;
        try
        {
            check(*session);
        }
        catch (...)
        {
            failure = std::current_exception();
        }

        const auto deadline = std::chrono::steady_clock::now() + kCompletionTimeout;
        bool late = false;
        for (;;)
        {
            const auto closed = session->Close();
            if (closed.canDestroy)
            {
                if (failure)
                {
                    std::rethrow_exception(failure);
                }
                Require(closed.status == SceneCloseStatus::Closed && !late,
                        "Fault or undelivered observations at fixture shutdown");
                return;
            }
            if (std::chrono::steady_clock::now() >= deadline)
            {
                // Do not unwind owners while a submission may still be in flight.
                if (failure)
                {
                    try
                    {
                        std::rethrow_exception(failure);
                    }
                    catch (const std::exception& error)
                    {
                        std::cerr << error.what() << '\n';
                    }
                    catch (...)
                    {
                    }
                }
                std::cerr << "Timed out settling the fixed work fixture" << std::endl;
                std::_Exit(EXIT_FAILURE);
            }
            if (closed.settlement.pendingPoint)
            {
                static_cast<void>(m_Device.GetGraphicsQueue().Wait(*closed.settlement.pendingPoint,
                                                                   Nanoseconds(kWaitSlice)));
            }
            const auto result = session->Poll();
            late |= !result.geometryWork.empty() || !result.probes.empty();
        }
    }

    std::shared_ptr<RetainedWorkList> FixedWorkFixture::CreateList(uint32_t entries) const
    {
        const rhi::BufferDesc desc{kItemBytes * entries, rhi::MemoryUsage::GpuOnly,
                                   rhi::BufferUsage::ShaderRead |
                                       rhi::BufferUsage::ShaderReadWrite |
                                       rhi::BufferUsage::CopySource};
        return std::make_shared<RetainedWorkList>(
            desc, std::get<rhi::OwnedBuffer>(m_Device.CreateBuffer(desc)));
    }

    std::variant<SceneViewReceipt, SceneSessionError>
    FixedWorkFixture::Submit(SceneSession& session, const SceneViewRequest& request,
                             FixedWorkMode mode, CompactOptions options,
                             std::shared_ptr<const AppendInspection>* inspection,
                             std::shared_ptr<detail::WorkConsumptionResult>* consumption) const
    {
        Require((!options.consume || ComparesCompact(mode)) &&
                    (!options.traceLoads || options.consume) &&
                    (options.fault == ConsumptionFault::None || options.traceLoads),
                "Consumer inspection requires a traced comparison");
        const auto& pipeline = mode == FixedWorkMode::Fallbacks  ? m_Fallbacks
                               : mode == FixedWorkMode::TopFirst ? m_TopFirst
                                                                 : m_Build;
        detail::GeometryWork work{
            .layout = options.consume         ? detail::WorkLayout::Detailed
                      : ComparesCompact(mode) ? detail::WorkLayout::Comparison
                                              : detail::WorkLayout::Fixed,
            .fixed = detail::FixedGeometryWork{m_Clear.GetHandle(), pipeline.GetHandle()},
            .request = {.frustumCulling =
                            mode != FixedWorkMode::All && mode != FixedWorkMode::CompareAll,
                        .capacity = options.capacity}};
        std::shared_ptr<AppendInspection> evidence;
        if (ComparesCompact(mode))
        {
            const auto& desc = detail::SceneSessionTestAccess::Read(session).desc;
            auto& queue = m_Device.GetGraphicsQueue();
            Require(!options.invalidSlot ||
                        (options.record && *options.invalidSlot < desc.instanceCapacity),
                    "Invalid input requires a recorded slot");
            Require(!options.preserve || options.retained,
                    "Preservation requires imported storage");
            std::optional<detail::CompactListImport> list;
            if (const auto& owner = options.retained)
            {
                const auto last = owner->state.GetLastUse();
                Require(!options.record && !options.guard &&
                            kItemBytes * options.capacity.value_or(desc.materialMapCapacity) ==
                                owner->desc.sizeBytes &&
                            last.has_value() == options.preserve &&
                            (!last || (queue.Owns(*last) &&
                                       std::get<rhi::CompletionStatus>(queue.Query(*last)) ==
                                           rhi::CompletionStatus::Completed)),
                        "A retained list requires the same completed storage");
                // Keep both the import snapshot and its backing allocation alive through cancellation.
                list.emplace(owner->buffer.GetHandle(), owner->desc,
                             std::shared_ptr<rendergraph::ImportedResource>(owner, &owner->state),
                             !options.preserve);
            }
            if (options.record || options.guard)
            {
                evidence = std::make_shared<AppendInspection>(options);
            }
            // Ordinary comparisons copy the actual production Append output.
            auto programs = detail::SceneSessionTestAccess::Programs(session);
            if (options.record)
            {
                programs.clear = m_ClearRecorded.GetHandle();
                programs.append = m_Record.GetHandle();
            }
            else if (options.guard || options.preserve)
            {
                programs.clear = (options.preserve ? m_Preserve : m_ClearCompact).GetHandle();
            }
            programs.list = std::move(list);
            programs.inspection = evidence;
            work.compact = std::move(programs);
        }
        else
        {
            Require(!options.capacity && !options.record && !options.guard &&
                        !options.invalidSlot && !options.retained && !options.preserve,
                    "Compact options require a comparison dispatch");
        }
        std::shared_ptr<detail::WorkConsumptionResult> checks;
        if (options.consume)
        {
            checks = std::make_shared<detail::WorkConsumptionResult>();
            work.consumer = detail::WorkConsumer{
                (options.traceLoads ? m_ClearTracedChecks : m_ClearChecks).GetHandle(),
                (options.traceLoads ? m_Trace : m_Consume).GetHandle(), checks,
                ConsumptionLayout(options), static_cast<uint32_t>(options.fault)};
        }
        auto result = detail::SceneSessionTestAccess::Submit(session, request, std::move(work));
        const auto* receipt = std::get_if<SceneViewReceipt>(&result);
        const bool granted =
            receipt && receipt->geometryWorkStatus == GeometryWorkObservationStatus::Submitted;
        if (consumption)
        {
            *consumption = granted ? std::move(checks) : nullptr;
        }
        if (inspection)
        {
            *inspection = granted ? std::move(evidence) : nullptr;
        }
        return result;
    }

    FixedWorkSubmission FixedWorkFixture::SubmitFrame(SceneSession& session,
                                                      const SceneViewDesc& view, uint32_t capacity,
                                                      uint32_t maps, uint64_t draws,
                                                      FixedWorkMode mode,
                                                      std::span<const SceneProbeRequest> probes,
                                                      CompactOptions options) const
    {
        std::shared_ptr<const AppendInspection> inspection;
        std::shared_ptr<detail::WorkConsumptionResult> consumption;
        auto inputs = options.consume
                          ? CaptureConsumptionInputs(detail::SceneSessionTestAccess::Read(session),
                                                     mode == FixedWorkMode::CompareFrustum)
                          : nullptr;
        auto submitted =
            Submit(session, {.view = view, .probes = probes, .includeGraphDiagnostics = true}, mode,
                   options, &inspection, &consumption);
        const auto& frame = std::get<SceneViewReceipt>(submitted);
        const auto& receipt = frame.publication;
        Require(frame.geometryWorkStatus == GeometryWorkObservationStatus::Submitted &&
                    !receipt.observationDiagnostic && frame.raster.draws == draws,
                "Unexpected observation status or direct draw count");
        FixedWorkSubmission submission{receipt,
                                       frame.raster,
                                       view,
                                       mode,
                                       maps,
                                       capacity,
                                       options,
                                       std::move(inspection),
                                       std::move(inputs),
                                       std::move(consumption)};
        CheckWorkGraph(submission);
        std::cout << "Direct draws=" << frame.raster.draws << " tableBytes=" << receipt.uploadBytes
                  << " geometryBytes=" << frame.raster.geometryUploadBytes
                  << " clear/sections/directory/padding=" << frame.raster.geometryClearBytes << '/'
                  << frame.raster.geometrySectionBytes << '/' << frame.raster.geometryDirectoryBytes
                  << '/' << frame.raster.geometryPaddingBytes << '\n';
        return submission;
    }

    std::vector<ObservedWork>
    FixedWorkFixture::Collect(SceneSession& session,
                              std::span<const FixedWorkSubmission> submissions,
                              std::span<const SceneProbeRequest> probes) const
    {
        Require(!submissions.empty() && (probes.empty() || submissions.size() == 1),
                "Only a single-frame collection may include probes");
        auto& queue = m_Device.GetGraphicsQueue();
        Require(std::get<rhi::CompletionStatus>(queue.Wait(submissions.back().publication.point,
                                                           Nanoseconds(kCompletionTimeout))) ==
                    rhi::CompletionStatus::Completed,
                "Timed out waiting for fixed work");
        auto polled = session.Poll();
        Require(polled.geometryWork.size() == submissions.size() &&
                    polled.probes.size() == probes.size() && !polled.settlement.diagnostic &&
                    !polled.settlement.geometryWorkPending && !polled.settlement.probesPending,
                "Missing or extra work results");
        std::vector<ObservedWork> observations;
        observations.reserve(submissions.size());
        for (size_t i = 0; i < submissions.size(); ++i)
        {
            auto& result = polled.geometryWork[i];
            const auto& request = submissions[i];
            const auto& receipt = request.publication;
            const auto& view = request.view;
            Require(
                result.publication.sequence == receipt.sequence &&
                    result.publication.sceneId == receipt.sceneId &&
                    result.publication.revision == receipt.revision &&
                    result.view.extent == view.extent &&
                    result.publication.point.GetValue() == receipt.point.GetValue() &&
                    queue.Owns(receipt.point) && queue.Owns(result.publication.point) &&
                    result.materialMapCapacity == request.maps &&
                    result.capacity == (ComparesCompact(request.mode)
                                            ? request.options.capacity.value_or(request.maps)
                                            : 0u) &&
                    result.request.capacity == request.options.capacity &&
                    result.request.frustumCulling == (request.mode != FixedWorkMode::All &&
                                                      request.mode != FixedWorkMode::CompareAll) &&
                    std::get<rhi::CompletionStatus>(queue.Query(result.publication.point)) ==
                        rhi::CompletionStatus::Completed &&
                    result.view.worldToView == view.worldToView &&
                    result.view.verticalFovRadians == view.verticalFovRadians &&
                    result.view.nearPlaneMeters == view.nearPlaneMeters &&
                    result.view.clearColor == view.clearColor && MatchesLight(view, result.view) &&
                    MatchesProjection(view, result.worldToClip),
                "Frozen submission identity or projection differs from the reference");
            auto& data = DeliveredWork(queue, request, result);
            const auto records = request.inspection
                                     ? request.inspection->Reservations(queue, receipt)
                                     : std::span<const WorkReservation>{};
            Require(data.statistics.has_value() == ComparesCompact(request.mode) &&
                        data.list.has_value() == data.statistics.has_value() &&
                        data.fixed.value().size() == request.maps &&
                        (!data.list ||
                         data.list->size() == request.options.capacity.value_or(request.maps)) &&
                        bool(request.inspection) ==
                            (request.options.guard || request.options.record) &&
                        records.size() == (request.options.record ? request.instances : 0u),
                    "Wrong frozen work or evidence length");
            observations.push_back({receipt,
                                    result.view,
                                    result.worldToClip,
                                    std::move(*data.fixed),
                                    {},
                                    {records.begin(), records.end()}});
            if (data.statistics)
            {
                observations.back().compact =
                    ObservedWork::Compact{*data.statistics, std::move(*data.list)};
            }
            if (request.options.consume)
            {
                CheckConsumptionEvidence(request, observations.back());
            }
        }
        for (size_t i = 0; i < probes.size(); ++i)
        {
            const auto& probe = polled.probes[i];
            Require(probe.publication.sequence == submissions.front().publication.sequence &&
                        probe.request.instance == probes[i].instance &&
                        probe.request.sectionIndex == probes[i].sectionIndex &&
                        std::holds_alternative<SceneProbeValue>(probe.value),
                    "Probe and work were delivered for different requests");
        }
        return observations;
    }

    ObservedWork FixedWorkFixture::Observe(SceneSession& session, const SceneViewDesc& view,
                                           uint32_t instances, uint32_t maps, uint32_t draws,
                                           FixedWorkMode mode, CompactOptions options) const
    {
        const std::array frame{
            SubmitFrame(session, view, instances, maps, draws, mode, {}, options)};
        auto results = Collect(session, frame);
        return std::move(results.front());
    }

    void FixedWorkFixture::CheckFrame(SceneSession& session, const FixedWorkFrame& expected,
                                      FixedWorkMode mode) const
    {
        const auto& [view, capacity, draws, items, probes] = expected;
        const auto inputs = CaptureFrustumInputs(session);
        const auto frame = SubmitFrame(session, view, capacity, static_cast<uint32_t>(items.size()),
                                       draws, mode, probes);
        const auto results = Collect(session, std::span{&frame, 1}, probes);
        const auto& receipt = frame.publication;
        const auto& actual = results.front().fixed;
        Require(actual.size() == items.size(), "Incorrect fixed array size");
        for (size_t i = 0; i < items.size(); ++i)
        {
            if (actual[i] != items[i])
            {
                throw std::runtime_error(
                    std::format("Publication {} slot {}: expected ({},{},{},{}), got ({},{},{},{})",
                                receipt.sequence, i, items[i].instanceSlot, items[i].sectionIndex,
                                items[i].instanceGeneration, items[i].geometryGeneration,
                                actual[i].instanceSlot, actual[i].sectionIndex,
                                actual[i].instanceGeneration, actual[i].geometryGeneration));
            }
        }
        const auto count =
            std::ranges::count_if(actual, [](auto item) { return item.instanceGeneration != 0; });
        if (ComparesCompact(mode))
        {
            Require(inputs.sceneId == receipt.sceneId && inputs.revision == receipt.revision &&
                        inputs.maps == items.size(),
                    "Unexpected frozen work input");
            std::vector<GeometryWorkItem> members;
            for (const auto& item : items)
            {
                if (item != GeometryWorkItem{})
                {
                    members.push_back(item);
                }
            }
            CheckCompactWork(results.front(), members, inputs.instances.size(), 0, true);
        }
        std::cout << "Fixed work: slots=" << capacity << ", maps=" << items.size()
                  << ", valid=" << count << ", sequence=" << receipt.sequence << '\n';
    }
}
