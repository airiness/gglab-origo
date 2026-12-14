#include <origo/render/test/FixedWorkFixture.h>

#include "SceneSessionTestAccess.h"
#include "SceneShaderTarget.h"

#include <SceneTestShaders/BuildFixedWork.h>
#include <SceneTestShaders/ClearFixedWork.h>
#include <origo/core/BinaryFile.h>
#include <origo/core/Require.h>
#include <origo/rhi/Device.h>

#include <algorithm>
#include <iostream>

namespace origo::render::test
{
    FixedWorkFixture::FixedWorkFixture(rhi::Device& device, const std::filesystem::path& directory)
        : m_Device(device)
    {
        namespace clear = shader::ids::SceneTestShaders::ClearFixedWork;
        namespace build = shader::ids::SceneTestShaders::BuildFixedWork;
        const auto load = [&](const char* file, shader::ShaderIdentity identity, uint64_t variant,
                              uint32_t constantBytes)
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
                {target.DescribeStage(entry, constantBytes, sizeof(SceneAbi::ClearIndices)),
                 entry.threadGroupSize}));
        };
        m_Clear = load("ClearFixedWork.orsc", {clear::kProgramId, clear::kLayoutSignature},
                       clear::kDefaultVariantId, 0);
        m_Build = load("BuildFixedWork.orsc", {build::kProgramId, build::kLayoutSignature},
                       build::kDefaultVariantId, sizeof(SceneAbi::SceneViewConstants));
    }

    void FixedWorkFixture::SetBudget(SceneSession& session, uint64_t bytes, size_t groups)
    {
        detail::SceneSessionTestAccess::SetBudget(session, bytes, groups);
    }

    std::variant<SceneViewReceipt, SceneSessionError>
    FixedWorkFixture::Submit(SceneSession& session, const SceneViewRequest& request) const
    {
        return detail::SceneSessionTestAccess::Submit(session, request,
                                                      {m_Clear.GetHandle(), m_Build.GetHandle()});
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
            const auto& build = find("Build fixed work");
            Require(groups(build) == (capacity + 63) / 64 &&
                        groups(find("Clear fixed work")) == (maps + 63) / 64,
                    "Fixed work dispatch did not cover the corresponding capacity");
            const auto& inputs = snapshot.graph.passes.at(build.pass).accesses;
            Require(inputs.size() == 6 && build.accesses.size() == 6 &&
                        inputs.back().mode == rg::AccessMode::ReadWrite,
                    "Generation requires the view, four tables and one initialized UAV");
            if (!draws)
            {
                return;
            }
            const auto& draw = find("Draw geometry section");
            const auto& raster = snapshot.graph.passes.at(draw.pass).accesses;
            for (size_t i = 0; i < 5; ++i)
            {
                const auto& input = inputs[i];
                const auto match =
                    std::ranges::find(raster, input.input, &rg::PlannedAccess::input);
                Require(input.use.stages == rhi::PipelineStage::ComputeShader &&
                            match != raster.end() && input.ranges == match->ranges &&
                            std::ranges::find(draw.accesses,
                                              static_cast<size_t>(match - raster.begin())) !=
                                draw.accesses.end() &&
                            std::ranges::find(build.accesses, i) != build.accesses.end(),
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

        using FixedItems = std::vector<GeometryWorkItem>;
    }

    void FixedWorkFixture::CheckFrame(SceneSession& session, uint32_t capacity,
                                      const FixedItems& expected,
                                      std::span<const SceneProbeRequest> probes) const
    {
        auto& device = m_Device;
        using origo::core::Require;
        const SceneViewDesc view{.extent = {32, 24}};
        auto submitted =
            Submit(session, {.view = view, .probes = probes, .includeGraphDiagnostics = true});
        const auto& frame = std::get<SceneViewReceipt>(submitted);
        const auto& receipt = frame.publication;
        const auto count =
            std::ranges::count_if(expected, [](auto item) { return item.instanceGeneration != 0; });
        Require(frame.geometryWorkStatus == GeometryWorkObservationStatus::Submitted &&
                    frame.raster.draws == static_cast<uint64_t>(count),
                "Enabled section count disagrees with direct draws");
        CheckFixedGraph(receipt, capacity, static_cast<uint32_t>(expected.size()), count != 0);
        Require(std::get<rhi::CompletionStatus>(device.GetGraphicsQueue().Wait(
                    receipt.point, 5'000'000'000)) == rhi::CompletionStatus::Completed,
                "Timed out waiting for fixed work");
        const auto polled = session.Poll();
        Require(polled.geometryWork.size() == 1 && polled.probes.size() == probes.size() &&
                    !polled.settlement.geometryWorkPending && !polled.settlement.probesPending,
                "Missing or extra work results");
        const auto& result = polled.geometryWork.front();
        Require(result.publication.sequence == receipt.sequence &&
                    result.publication.sceneId == receipt.sceneId &&
                    result.publication.revision == receipt.revision &&
                    result.view.extent == view.extent &&
                    result.publication.point.GetValue() == receipt.point.GetValue() &&
                    std::get<rhi::CompletionStatus>(device.GetGraphicsQueue().Query(
                        result.publication.point)) == rhi::CompletionStatus::Completed &&
                    result.worldToClip ==
                        origo::math::PerspectiveReverseZInfinite(
                            view.verticalFovRadians, 32.0f / 24.0f, view.nearPlaneMeters) &&
                    std::get<FixedItems>(result.fixed) == expected,
                "Fixed array or frozen submission identity differs from the independent reference");
        for (size_t i = 0; i < probes.size(); ++i)
        {
            const auto& probe = polled.probes[i];
            Require(probe.publication.sequence == receipt.sequence &&
                        probe.request.instance == probes[i].instance &&
                        probe.request.sectionIndex == probes[i].sectionIndex &&
                        std::holds_alternative<SceneProbeValue>(probe.value),
                    "Probe and work were delivered for different requests");
        }
        std::cout << "Fixed work: slots=" << capacity << ", maps=" << expected.size()
                  << ", valid=" << count << ", sequence=" << receipt.sequence << '\n';
    }
}
