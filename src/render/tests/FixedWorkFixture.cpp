#include <origo/render/test/FixedWorkFixture.h>
#include <origo/render/test/FrustumReference.h>

#include "SceneSessionImpl.h"
#include "SceneShaderTarget.h"

#include <SceneTestShaders/BuildFixedWork.h>
#include <SceneTestShaders/ClearFixedWork.h>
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
                           FixedGeometryWork work)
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
                              uint32_t constantBytes, uint32_t pushBytes)
        {
            const auto bytes =
                std::get<std::vector<std::byte>>(core::ReadBinaryFile(directory / file));
            const auto target = detail::GetSceneShaderTarget(device.GetBindlessInfo()->strategy);
            const auto container =
                std::get<shader::ShaderContainer>(shader::ShaderContainer::Open(bytes));
            const auto entry = std::get<shader::ShaderEntry>(container.FindEntry(
                identity, target.MakeKey(variant, shader::ShaderStage::Compute)));
            core::Require(detail::MatchesSceneTableGroup(entry.threadGroupSize),
                          "Fixed work must use the planned scene group size");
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
        return detail::SceneSessionTestAccess::Submit(
            session, request,
            {.clear = m_Clear.GetHandle(),
             .generate = pipeline.GetHandle(),
             .frustumCulling = mode != FixedWorkMode::All});
    }

    namespace
    {
        namespace rg = rendergraph;
        void CheckFixedGraph(const ScenePublishReceipt& receipt, uint32_t capacity, uint32_t maps,
                             bool draws)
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
        CheckFixedGraph(receipt, capacity, maps, draws != 0);
        return {receipt, frame.raster, view};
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
            Require(result.publication.sequence == receipt.sequence &&
                        result.publication.sceneId == receipt.sceneId &&
                        result.publication.revision == receipt.revision &&
                        result.view.extent == view.extent &&
                        result.publication.point.GetValue() == receipt.point.GetValue() &&
                        queue.Owns(receipt.point) &&
                        std::get<rhi::CompletionStatus>(queue.Query(result.publication.point)) ==
                            rhi::CompletionStatus::Completed &&
                        result.view.worldToView == view.worldToView &&
                        result.view.verticalFovRadians == view.verticalFovRadians &&
                        result.view.nearPlaneMeters == view.nearPlaneMeters &&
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
        std::cout << "Fixed work: slots=" << capacity << ", maps=" << items.size()
                  << ", valid=" << count << ", sequence=" << receipt.sequence << '\n';
    }
}
