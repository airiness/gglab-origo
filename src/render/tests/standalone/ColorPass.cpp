#include "ColorPass.h"
#include "Output.h"
#include "Squares.h"

#if defined(SCENE_RESOLUTION)
#include <Project/ResolutionPattern.h>
#else
#include <Project/SwapChannels.h>
#endif
#include <origo/core/BinaryFile.h>
#include <origo/rhi/Device.h>
#include <origo/shader/ShaderContainer.h>

#include <algorithm>
#include <iostream>

namespace standalone
{
    namespace
    {
        namespace rg = origo::rendergraph;
        namespace rhi = origo::rhi;
        namespace shader = origo::shader;

        rhi::OwnedGraphicsPipeline LoadPipeline(rhi::Device& device,
                                                const std::filesystem::path& directory)
        {
#if defined(SCENE_RESOLUTION)
            namespace program = shader::ids::Project::ResolutionPattern;
            constexpr auto path = "Project/ResolutionPattern.orsc";
            constexpr auto mismatch = "Wrong ResolutionPattern program or profile";
#else
            namespace program = shader::ids::Project::SwapChannels;
            constexpr auto path = "Project/SwapChannels.orsc";
            constexpr auto mismatch = "Wrong SwapChannels program or profile";
#endif
            static_assert(program::kDefaultVertexPushSizeBytes == sizeof(uint32_t) &&
                          program::kDefaultFragmentPushSizeBytes == sizeof(uint32_t));
            auto file = origo::core::ReadBinaryFile(directory / path);
            Require(!file.index(), std::string("Cannot read ") + path);
            const auto bytes = Take(std::move(file));
            const auto container = Take(shader::ShaderContainer::Open(bytes));
            const auto binding = device.GetBindlessInfo().value().strategy;
            const bool vulkan = binding == rhi::BindlessStrategy::VulkanMutableV1;
            const auto stage = [&](shader::ShaderStage entry, rhi::ShaderStage type)
            {
                const shader::ShaderKey key{vulkan ? shader::TargetProfile::VulkanSpirv16
                                                   : shader::TargetProfile::D3d12Sm66,
                                            vulkan ? shader::BindingStrategy::VulkanMutableV1
                                                   : shader::BindingStrategy::D3d12DirectV1,
                                            program::kDefaultVariantId, entry};
                const auto result =
                    container.FindEntry({program::kProgramId, program::kLayoutSignature}, key);
                Require(!result.index(), mismatch);
                const auto& code = std::get<shader::ShaderEntry>(result);
                return rhi::PipelineShader{type,
                                           vulkan ? rhi::ShaderProfile::VulkanSpirv16
                                                  : rhi::ShaderProfile::D3d12Sm66,
                                           binding,
                                           code.entryPoint,
                                           code.bytecode,
                                           0,
                                           sizeof(uint32_t)};
            };
            return Take(device.CreateGraphicsPipeline(
                {stage(shader::ShaderStage::Vertex, rhi::ShaderStage::Vertex),
                 stage(shader::ShaderStage::Fragment, rhi::ShaderStage::Fragment),
                 rhi::TextureFormat::Rgba8Unorm}));
        }

        bool FullColor(const rg::ResourceRange& range)
        {
            return range == rg::ResourceRange{rg::TextureRange{}};
        }

        void CheckScene(const render::SceneViewReceipt& frame, bool enabled)
        {
            const auto& pub = frame.publication;
            const auto& snapshot = *std::get<std::shared_ptr<const render::SceneGraphDiagnostics>>(
                pub.graphDiagnostics);
            const auto& graph = snapshot.graph;
            const auto& run = snapshot.run;
            Require(run.point && run.point->GetValue() == pub.point.GetValue(),
                    "Missing scene submission");

            // Follow attachment tokens and the recorded descriptor, independent of pass names.
            std::optional<rg::VersionId> geometry;
            std::optional<rg::VersionId> processed;
            std::optional<rg::PassIndex> geometryPass;
            std::optional<rg::PassIndex> finalPass;
            size_t draws = 0;
            size_t bindings = 0;
            for (const auto& command : run.commands)
            {
                if (!std::holds_alternative<rhi::DrawArguments>(command.arguments))
                {
                    continue;
                }
                const auto& accesses = graph.passes.at(command.pass).accesses;
                for (const auto index : command.accesses)
                {
                    if (accesses.at(index).use.usage == rg::Usage::Sampled)
                    {
                        ++bindings;
                    }
                }
                const auto& target = accesses.at(command.accesses.at(0));
                Require(target.use.usage == rg::Usage::ColorAttachment && target.output &&
                            target.ranges.size() == 1 && FullColor(target.ranges[0]),
                        "Unexpected draw target");
                if (draws < frame.raster.draws)
                {
                    Require(!geometry ||
                                (*geometry == *target.output && geometryPass == command.pass),
                            "Geometry changed target");
                    geometry = target.output;
                    geometryPass = command.pass;
                }
                else
                {
                    Require(enabled && geometry && !processed && command.accesses.size() == 2 &&
                                std::get<rhi::DrawArguments>(command.arguments).vertexCount == 3,
                            "Unexpected color draw");
                    const auto& input = accesses.at(command.accesses[1]);
                    Require(input.use.usage == rg::Usage::Sampled && input.input == *geometry &&
                                input.sources.size() == 1 &&
                                input.sources[0].producer == geometryPass &&
                                input.sources[0].version == geometry->version &&
                                FullColor(input.sources[0].range) &&
                                target.output->resource != geometry->resource,
                            "Color pass did not sample the geometry version");
                    processed = target.output;
                }
                finalPass = command.pass;
                ++draws;
            }
            const auto isColor = [](const auto& allocation)
            {
                const auto* image = std::get_if<rhi::TextureDesc>(&allocation.spec);
                return image && image->format == rhi::TextureFormat::Rgba8Unorm;
            };
            const auto colors = std::ranges::count_if(graph.resources, isColor);
            const auto transients = std::ranges::count_if(run.allocations, isColor);
            Require(geometry && frame.raster.draws == 4 && processed.has_value() == enabled &&
                        bindings == size_t(enabled) && colors == 1 + int(enabled) &&
                        (enabled || transients == 0),
                    "Unexpected color pass or allocation");
            const auto expected = processed.value_or(*geometry);
            const auto result =
                std::ranges::find_if(graph.exports, [](const auto& access)
                                     { return access.use.usage == rg::Usage::Sampled; });
            Require(result != graph.exports.end() && result->sources.size() == 1,
                    "Missing color export");
            const auto& source = result->sources[0];
            const auto& resource = graph.resources.at(result->input.resource);
            std::cout << "scene sequence=" << pub.sequence << " geometry=" << geometry->resource
                      << "/" << geometry->version << " selected=" << expected.resource << "/"
                      << expected.version << " exported=" << result->input.resource << "/"
                      << result->input.version << " producer=" << source.producer.value()
                      << " lastDraw=" << finalPass.value() << " colors=" << colors
                      << " transients=" << transients << " bindings=" << bindings
                      << " previous=" << resource.initial.stateRevision << '\n';
            Require(result->input == expected && source.producer == finalPass &&
                        source.version == expected.version && FullColor(source.range) &&
                        resource.origin == rg::ResourceOrigin::Imported &&
                        resource.initial.stateRevision + 1 == frame.color.GetContentRevision(),
                    "Export did not select the final recorded color");
        }
    }

    void RunColorPass(rhi::Device& device, render::SceneSession& session,
                      rhi::OwnedGraphicsPipeline& pipeline, const std::filesystem::path& directory,
                      bool observe)
    {
        const auto initial = session.GetState();
        uint64_t sequence = initial.sequence;
        struct Step
        {
            Composition composition;
            bool enabled = false;
            float alpha = 0.6f;
        };
#if defined(SCENE_RESOLUTION)
        constexpr rhi::Extent2D native{1280, 720};
        constexpr rhi::Extent2D small{960, 540};
        constexpr rhi::Extent2D standard{800, 600};
        constexpr Step steps[]{
            {{native}},
            {{native, small}},
            {{native, native}},
            {{native, small}, true, 1},
            {{native, small, render::SceneOutputEncoding::Srgb}, true, 1},
            {{native, small}, true},
            {{native, standard}, true, 1},
            {{{1281, 720}, small}, true, 1},
            {{{1280, 721}, small}, true, 1},
        };
#else
        constexpr Step steps[]{{{}}, {{}, true}, {{}}};
#endif
        for (const auto& [composition, enabled, alpha] : steps)
        {
            render::SceneViewDesc view{.extent = composition.source.value_or(composition.target),
                                       .clearColor = {0.2f, 0.4f, 0.8f, alpha}};
            if (enabled)
            {
                if (pipeline.GetHandle() == rhi::GraphicsPipelineHandle{})
                {
                    pipeline = LoadPipeline(device, directory);
                }
                view.colorPass = pipeline.GetHandle();
            }
            auto frame =
                Take(session.SubmitView({.view = view, .includeGraphDiagnostics = observe}));
            const auto& pub = frame.publication;
            ++sequence;
            Require(pub.sequence == sequence && pub.sceneId == initial.sceneId &&
                        pub.revision == initial.acceptedRevision &&
                        session.GetState().sequence == sequence && frame.raster.draws == 4 &&
                        frame.raster.geometryUploads == (sequence == 1) &&
                        (sequence == 1 || !pub.uploadBytes),
                    "Changing a pass changed the published scene");
            // Read the real output even when a later diagnostic rejects the selected producer.
            WriteOutput(device, session, frame, composition);
            std::cout << " enabled=" << enabled << " diagnostics=" << observe << '\n';
            if (observe)
            {
                CheckScene(frame, enabled);
            }
            else
            {
                Require(std::holds_alternative<std::monostate>(pub.graphDiagnostics),
                        "Unexpected diagnostics");
            }
        }
    }
}
