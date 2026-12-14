#include <origo/render/test/FixedWorkFixture.h>
#include <origo/render/test/FrustumReference.h>

#include "SceneSessionImpl.h"
#include "SceneShaderTarget.h"

#include <SceneTestShaders/AppendWork.h>
#include <SceneTestShaders/BuildFixedWork.h>
#include <SceneTestShaders/ClearCompactWork.h>
#include <SceneTestShaders/ClearFixedWork.h>
#include <SceneTestShaders/FinalizeWork.h>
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
        FrustumInputs inputs{scene.id, scene.acceptedRevision, scene.desc.materialMapCapacity, {}};
        for (uint32_t slot = 0; slot < scene.instances.size(); ++slot)
        {
            const auto& entry = scene.instances[slot];
            if (!entry.value || !entry.value->rasterEnabled)
            {
                continue;
            }
            const auto& instance = *entry.value;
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
        constexpr auto kCompletionTimeout = 5s;
        constexpr auto kWaitSlice = 10ms;
        constexpr uint64_t Nanoseconds(std::chrono::nanoseconds time)
        {
            return static_cast<uint64_t>(time.count());
        }
    }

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
            core::Require(entry.threadGroupSize == std::array{threads, 1u, 1u},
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
        namespace finish = shader::ids::SceneTestShaders::FinalizeWork;
        m_ClearCompact = load("ClearCompactWork.orsc", {reset::kProgramId, reset::kLayoutSignature},
                              reset::kDefaultVariantId, 0, sizeof(SceneAbi::ClearCompactIndices));
        m_Append = load("AppendWork.orsc", {append::kProgramId, append::kLayoutSignature},
                        append::kDefaultVariantId, sizeof(SceneAbi::SceneViewConstants),
                        sizeof(SceneAbi::AppendWorkIndices));
        m_Finalize = load("FinalizeWork.orsc", {finish::kProgramId, finish::kLayoutSignature},
                          finish::kDefaultVariantId, 0, sizeof(SceneAbi::FinalizeWorkIndices), 1);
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
                core::Require(closed.status == SceneCloseStatus::Closed && !late,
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

    std::variant<SceneViewReceipt, SceneSessionError>
    FixedWorkFixture::Submit(SceneSession& session, const SceneViewRequest& request,
                             FixedWorkMode mode) const
    {
        const auto& pipeline = mode == FixedWorkMode::Fallbacks  ? m_Fallbacks
                               : mode == FixedWorkMode::TopFirst ? m_TopFirst
                                                                 : m_Build;
        detail::GeometryWork work{.fixed = {m_Clear.GetHandle(), pipeline.GetHandle()},
                                  .frustumCulling = mode != FixedWorkMode::All &&
                                                    mode != FixedWorkMode::CompareAll};
        if (ComparesCompact(mode))
        {
            work.compact = detail::CompactWorkPrograms{
                m_ClearCompact.GetHandle(), m_Append.GetHandle(), m_Finalize.GetHandle()};
        }
        return detail::SceneSessionTestAccess::Submit(session, request, work);
    }

    namespace
    {
        namespace rg = rendergraph;
        void CheckCompactGraph(const SceneGraphDiagnostics& snapshot,
                               const rg::RecordedCommand& build, uint32_t capacity, uint32_t maps)
        {
            using core::Require;
            const auto& graph = snapshot.graph;
            const auto& run = snapshot.run;
            const auto dispatch = [&](std::string_view name, uint32_t groups,
                                      size_t bindings) -> const rg::RecordedCommand&
            {
                const auto it = std::ranges::find(run.commands, name, &rg::RecordedCommand::name);
                Require(it != run.commands.end() &&
                            std::get<std::array<uint32_t, 3>>(it->arguments) ==
                                std::array{groups, 1u, 1u} &&
                            it->accesses.size() == bindings &&
                            graph.passes.at(it->pass).accesses.size() == bindings,
                        "Incorrect work dispatch or binding count");
                for (size_t i = 0; i < bindings; ++i)
                {
                    Require(std::ranges::count(it->accesses, i) == 1, "Unbound work access");
                }
                return *it;
            };
            const auto& clear = dispatch("Clear compact work", 1 + (maps - 1) / 64, 3);
            const auto& append = dispatch("Append work", 1 + (capacity - 1) / 64, 8);
            const auto& finish = dispatch("Finalize work", 1, 2);
            const auto& init = graph.passes.at(clear.pass).accesses;
            const auto& generate = graph.passes.at(append.pass).accesses;
            const auto& finalize = graph.passes.at(finish.pass).accesses;
            const auto& fixed = graph.passes.at(build.pass).accesses;
            for (size_t i = 0; i < 5; ++i)
            {
                Require(
                    generate[i].input == fixed[i].input && generate[i].ranges == fixed[i].ranges &&
                        generate[i].use == fixed[i].use && generate[i].mode == rg::AccessMode::Read,
                    "Append must read the same view and scattered tables as fixed work");
            }
            const auto follows = [](const rg::PlannedAccess& read, const rg::PlannedAccess& write,
                                    rg::PassIndex producer)
            {
                return read.input == write.output && read.ranges == write.ranges &&
                       read.sources.size() == 1 && read.sources[0].producer == producer;
            };
            for (size_t i = 0; i < init.size(); ++i)
            {
                const auto& output = generate[5 + i];
                Require(init[i].coverage == rg::WriteCoverage::FullOverwrite &&
                            init[i].mode == rg::AccessMode::Write &&
                            init[i].use.usage == rg::Usage::StructuredUav &&
                            output.use == init[i].use && output.mode == rg::AccessMode::ReadWrite &&
                            follows(output, init[i], clear.pass),
                        "Append lost an initialized UAV version");
            }
            Require(follows(finalize[0], generate[6], append.pass) &&
                        finalize[0].use.usage == rg::Usage::ShaderResource &&
                        finalize[0].use.stages == rhi::PipelineStage::ComputeShader &&
                        finalize[1].mode == rg::AccessMode::Write &&
                        finalize[1].use.usage == rg::Usage::StructuredUav &&
                        finalize[1].coverage == rg::WriteCoverage::FullOverwrite &&
                        std::ranges::any_of(run.barriers,
                                            [&](const auto& recorded)
                                            {
                                                const auto& barrier = recorded.barrier;
                                                return barrier.resource ==
                                                           finalize[0].input.resource &&
                                                       barrier.beforePass == finish.pass;
                                            }),
                    "Finalize must read synchronized raw counts and write the entire bucket");
            uint64_t bytes = 0;
            const auto checkCopy = [&](std::string_view name, const rg::PlannedAccess& source,
                                       rg::PassIndex producer, uint64_t size)
            {
                const auto it = std::ranges::find(graph.passes, name, &rg::PlannedPass::name);
                Require(it != graph.passes.end() && it->accesses.size() == 2 &&
                            std::ranges::find(run.passes,
                                              static_cast<size_t>(it - graph.passes.begin())) !=
                                run.passes.end(),
                        "Work copy was not recorded");
                const auto& read = it->accesses[0];
                const auto& write = it->accesses[1];
                Require(follows(read, source, producer) &&
                            read.use.usage == rg::Usage::CopySource && read.ranges.size() == 1 &&
                            std::get<rhi::BufferRange>(read.ranges[0]) ==
                                rhi::BufferRange{0, size} &&
                            write.ranges == read.ranges &&
                            write.use.usage == rg::Usage::CopyDestination &&
                            std::ranges::any_of(graph.exports,
                                                [&](const auto& host)
                                                {
                                                    return host.input == write.output &&
                                                           host.ranges == write.ranges &&
                                                           host.use.usage == rg::Usage::HostRead;
                                                }),
                        "Readback did not copy and export the final work range");
                bytes += size;
            };
            checkCopy("Copy fixed work", fixed.back(), build.pass, 16ull * maps);
            checkCopy("Copy compact work", generate[5], append.pass, 16ull * maps);
            checkCopy("Copy work counts", generate[6], append.pass, 16);
            checkCopy("Copy work diagnostics", generate[7], append.pass, 16);
            checkCopy("Copy work bucket", finalize[1], finish.pass, 16);
            std::cout << "Work graph: clear/append/finalize passes=" << clear.pass << '/'
                      << append.pass << '/' << finish.pass << " groups=" << 1 + (maps - 1) / 64
                      << '/' << 1 + (capacity - 1) / 64
                      << "/1 counts=" << finalize[0].input.resource << ':'
                      << finalize[0].input.version << " hostCopies=5 bytes=" << bytes << '\n';
        }

        void CheckFixedGraph(const ScenePublishReceipt& receipt, uint32_t capacity, uint32_t maps,
                             bool draws, bool compare)
        {
            using origo::core::Require;
            const auto& snapshot =
                *std::get<std::shared_ptr<const SceneGraphDiagnostics>>(receipt.graphDiagnostics);
            const auto& commands = snapshot.run.commands;
            const auto find = [&](std::string_view name) -> const rg::RecordedCommand&
            {
                const auto it = std::ranges::find(commands, name, &rg::RecordedCommand::name);
                Require(it != commands.end(), "Missing scene command");
                return *it;
            };
            const auto groups = [&](const rg::RecordedCommand& command)
            { return std::get<std::array<uint32_t, 3>>(command.arguments)[0]; };
            constexpr uint32_t kExpectedThreads = 64;
            constexpr size_t kTableCount = 4;
            constexpr size_t kViewInputs = 1 + kTableCount;
            constexpr size_t kBuildBindings = kViewInputs + 1;
            const auto expectedGroups = [](uint32_t count)
            { return 1 + (count - 1) / kExpectedThreads; };
            const auto& build = find("Build fixed work");
            Require(groups(build) == expectedGroups(capacity) &&
                        groups(find("Clear fixed work")) == expectedGroups(maps),
                    "Fixed work dispatch did not cover the corresponding capacity");
            const auto& inputs = snapshot.graph.passes.at(build.pass).accesses;
            Require(inputs.size() == kBuildBindings && build.accesses.size() == kBuildBindings &&
                        inputs.back().mode == rg::AccessMode::ReadWrite,
                    "Generation requires the view, four tables and one initialized UAV");
            for (size_t i = 0; i < kViewInputs; ++i)
            {
                Require(inputs[i].use.stages == rhi::PipelineStage::ComputeShader &&
                            std::ranges::find(build.accesses, i) != build.accesses.end(),
                        "Generation did not bind the frozen root and every scene table");
            }
            if (compare)
            {
                CheckCompactGraph(snapshot, build, capacity, maps);
            }
            else
            {
                Require(std::ranges::find(commands, "Append work", &rg::RecordedCommand::name) ==
                            commands.end(),
                        "Unexpected compact dispatch");
            }
            if (!draws)
            {
                return;
            }
            const auto& draw = find("Draw geometry section");
            const auto& raster = snapshot.graph.passes.at(draw.pass).accesses;
            for (size_t i = 0; i < kViewInputs; ++i)
            {
                const auto& input = inputs[i];
                const auto match =
                    std::ranges::find(raster, input.input, &rg::PlannedAccess::input);
                Require(match != raster.end() && input.ranges == match->ranges &&
                            std::ranges::find(draw.accesses,
                                              static_cast<size_t>(match - raster.begin())) !=
                                draw.accesses.end(),
                        "Draw and fixed work did not independently bind the same input version");
                if (i && receipt.uploadCounts[i - 1])
                {
                    Require(input.input.version > 0 && !input.sources.empty() &&
                                input.sources.front().producer &&
                                snapshot.graph.passes.at(*input.sources.front().producer)
                                    .name.starts_with("Scatter scene table"),
                            "Generation did not read the scattered table");
                }
            }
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

    FixedWorkSubmission FixedWorkFixture::SubmitFrame(
        SceneSession& session, const SceneViewDesc& view, uint32_t capacity, uint32_t maps,
        uint64_t draws, FixedWorkMode mode, std::span<const SceneProbeRequest> probes) const
    {
        auto submitted = Submit(
            session, {.view = view, .probes = probes, .includeGraphDiagnostics = true}, mode);
        const auto& frame = std::get<SceneViewReceipt>(submitted);
        const auto& receipt = frame.publication;
        core::Require(frame.geometryWorkStatus == GeometryWorkObservationStatus::Submitted &&
                          !receipt.observationDiagnostic && frame.raster.draws == draws,
                      "Unexpected observation status or direct draw count");
        CheckFixedGraph(receipt, capacity, maps, draws != 0, ComparesCompact(mode));
        std::cout << "Direct draws=" << frame.raster.draws << " tableBytes=" << receipt.uploadBytes
                  << " geometryBytes=" << frame.raster.geometryUploadBytes << '\n';
        return {receipt, frame.raster, view, mode};
    }

    std::vector<GeometryWorkResult>
    FixedWorkFixture::Collect(SceneSession& session,
                              std::span<const FixedWorkSubmission> submissions,
                              std::span<const SceneProbeRequest> probes) const
    {
        using core::Require;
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
        for (size_t i = 0; i < submissions.size(); ++i)
        {
            const auto& result = polled.geometryWork[i];
            const auto& receipt = submissions[i].publication;
            const auto& view = submissions[i].view;
            if (const auto* failure = std::get_if<SceneSessionError>(&result.fixed))
            {
                if (const auto* error = std::get_if<GeometryWorkError>(&failure->cause))
                {
                    throw std::runtime_error(
                        std::format("Sequence {}: {}.{} is {} (expected {})", receipt.sequence,
                                    error->resource, error->field, error->actual, error->expected));
                }
                throw std::runtime_error("Work observation failed");
            }
            Require(result.publication.sequence == receipt.sequence &&
                        result.publication.sceneId == receipt.sceneId &&
                        result.publication.revision == receipt.revision &&
                        result.view.extent == view.extent &&
                        result.publication.point.GetValue() == receipt.point.GetValue() &&
                        queue.Owns(receipt.point) && queue.Owns(result.publication.point) &&
                        result.compact.has_value() == ComparesCompact(submissions[i].mode) &&
                        std::get<rhi::CompletionStatus>(queue.Query(result.publication.point)) ==
                            rhi::CompletionStatus::Completed &&
                        result.view.worldToView == view.worldToView &&
                        result.view.verticalFovRadians == view.verticalFovRadians &&
                        result.view.nearPlaneMeters == view.nearPlaneMeters &&
                        result.view.clearColor == view.clearColor &&
                        MatchesLight(view, result.view) &&
                        MatchesProjection(view, result.worldToClip),
                    "Frozen submission identity or projection differs from the reference");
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
        return std::move(polled.geometryWork);
    }

    void FixedWorkFixture::CheckFrame(SceneSession& session, const FixedWorkFrame& expected,
                                      FixedWorkMode mode) const
    {
        using core::Require;
        const auto& [view, capacity, draws, items, probes] = expected;
        const auto inputs = CaptureFrustumInputs(session);
        const auto frame = SubmitFrame(session, view, capacity, static_cast<uint32_t>(items.size()),
                                       draws, mode, probes);
        const auto results = Collect(session, std::span{&frame, 1}, probes);
        const auto& receipt = frame.publication;
        const auto& actual = std::get<std::vector<GeometryWorkItem>>(results.front().fixed);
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
