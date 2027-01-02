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
#if !defined(SCENE_MESH_COLOR)
            constexpr auto path = "Project/SwapChannels.orsc";
#endif
            constexpr auto mismatch = "Wrong SwapChannels program or profile";
#endif
            static_assert(program::kDefaultVertexPushSizeBytes == sizeof(uint32_t) &&
                          program::kDefaultFragmentPushSizeBytes == sizeof(uint32_t));
#if defined(SCENE_MESH_COLOR)
            const auto bytes = ReadSwapProgram(directory);
#else
            auto file = origo::core::ReadBinaryFile(directory / path);
            Require(!file.index(), std::string("Cannot read ") + path);
            const auto bytes = Take(std::move(file));
#endif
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

        void CheckResolveSample(const rg::GraphRunRecord& run, size_t i, size_t sampled)
        {
            const auto inputs =
                std::ranges::find(run.shaderInputs, i, &rg::RecordedShaderInputs::commandIndex);
            Require(run.inputStatus == rg::ShaderInputStatus::Available &&
                        inputs != run.shaderInputs.end(),
                    "Missing resolve inputs");
            const auto field =
                std::ranges::find(inputs->fields, "visibility", &rg::RecordedPushField::name);
            Require(field != inputs->fields.end(), "Missing visibility descriptor");
            const auto& view = std::get<rg::RecordedView>(field->value);
            Require(view.kind == rhi::DescriptorKind::SampledTexture && view.access == sampled,
                    "Resolve descriptor did not reference the recorded attachment");
        }

        void CheckScene(const render::SceneViewReceipt& frame, bool enabled)
        {
            const auto& pub = frame.publication;
            const auto* snapshot =
                std::get_if<std::shared_ptr<const render::SceneGraphDiagnostics>>(
                    &pub.graphDiagnostics);
            Require(snapshot && *snapshot, "Missing scene graph");
            const auto& graph = (*snapshot)->graph;
            const auto& run = (*snapshot)->run;
            Require(run.point && run.point->GetValue() == pub.point.GetValue(),
                    "Missing scene submission");

            // Track graph-local versions through recorded attachment and descriptor tokens.
            const bool mesh = frame.mesh.has_value();
            std::optional<rg::VersionId> visibility;
            std::optional<rg::PassIndex> visibilityPass;
            std::optional<rg::VersionId> geometry;
            std::optional<rg::PassIndex> geometryPass;
            std::optional<rg::VersionId> processed;
            std::optional<rg::PassIndex> finalPass;
            size_t draws = 0;
            size_t bindings = 0;
            for (size_t i = 0; i < run.commands.size(); ++i)
            {
                const auto& command = run.commands[i];
                const auto* indirect = std::get_if<rg::RecordedMeshDraw>(&command.arguments);
                const auto* draw = std::get_if<rhi::DrawArguments>(&command.arguments);
                if (!draw && !indirect)
                {
                    continue;
                }
                const auto& accesses = graph.passes.at(command.pass).accesses;
                const auto& target = accesses.at(command.accesses.at(0));
                Require(target.use.usage == rg::Usage::ColorAttachment && target.output &&
                            target.ranges.size() == 1 && FullColor(target.ranges[0]),
                        "Unexpected draw target");
                const auto& image =
                    std::get<rhi::TextureDesc>(graph.resources.at(target.output->resource).spec);
                Require(image.format == rhi::TextureFormat::Rgba8Unorm,
                        "Expected a linear color attachment");
                std::optional<size_t> sampled;
                for (const auto index : command.accesses)
                {
                    if (accesses.at(index).use.usage == rg::Usage::Sampled)
                    {
                        Require(!sampled, "Unexpected second sampled input");
                        sampled = index;
                        ++bindings;
                    }
                }
                if (indirect)
                {
                    const auto& argument = accesses.at(indirect->argumentAccess);
                    Require(mesh && !visibility && !draws && !sampled &&
                                command.accesses.at(1) == indirect->argumentAccess &&
                                argument.use.usage == rg::Usage::IndirectArgument &&
                                indirect->bytes ==
                                    rhi::BufferRange{0, sizeof(rhi::MeshIndirectRecord)} &&
                                argument.ranges.size() == 1 &&
                                argument.ranges.front() == rg::ResourceRange{indirect->bytes},
                            "Expected a single Mesh visibility command");
                    visibility = target.output;
                    visibilityPass = command.pass;
                    continue;
                }
                if (draws < frame.raster.draws)
                {
                    Require(!mesh && !sampled &&
                                (!geometry ||
                                 (*geometry == *target.output && geometryPass == command.pass)),
                            "Geometry changed target");
                    geometry = target.output;
                    geometryPass = command.pass;
                }
                else
                {
                    const bool resolve = mesh && !geometry;
                    const auto source = resolve ? visibility : geometry;
                    const auto producer = resolve ? visibilityPass : geometryPass;
                    Require(
                        source && producer && sampled && draw->vertexCount == 3 &&
                            (resolve || (enabled && !processed && command.accesses.size() == 2)),
                        "Unexpected full-screen draw");
                    const auto& input = accesses.at(*sampled);
                    Require(input.use.stages == rhi::PipelineStage::FragmentShader &&
                                input.input == *source && input.ranges.size() == 1 &&
                                FullColor(input.ranges.front()) && input.sources.size() == 1 &&
                                input.sources[0].producer == producer &&
                                input.sources[0].version == source->version &&
                                FullColor(input.sources[0].range) &&
                                target.output->resource != source->resource,
                            "Draw did not sample the preceding full color version");
                    if (resolve)
                    {
                        CheckResolveSample(run, i, *sampled);
                        geometry = target.output;
                        geometryPass = command.pass;
                        std::cout << "visibility sequence=" << pub.sequence
                                  << " target=" << visibility->resource << "/"
                                  << visibility->version << " sampled=" << input.input.resource
                                  << "/" << input.input.version << " producer=" << *visibilityPass
                                  << " resolve=" << *geometryPass
                                  << " passCount=" << graph.passes.size()
                                  << " resolved=" << geometry->resource << "/" << geometry->version
                                  << " range=color:0+1:0+1\n";
                    }
                    else
                    {
                        processed = target.output;
                    }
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
            // Mesh always keeps a visibility attachment and its resolve sample. Only
            // the optional exchange adds another transient color and sampled view.
            const auto sampledCount = int(mesh) + int(enabled);
            Require(geometry && visibility.has_value() == mesh &&
                        processed.has_value() == enabled &&
                        draws == frame.raster.draws + sampledCount &&
                        bindings == size_t(sampledCount) && colors == 1 + sampledCount &&
                        transients == sampledCount,
                    "Unexpected color pass or allocation");
            const auto expected = processed.value_or(*geometry);
            const auto isSampled = [](const auto& access)
            { return access.use.usage == rg::Usage::Sampled; };
            const auto result = std::ranges::find_if(graph.exports, isSampled);
            Require(std::ranges::count_if(graph.exports, isSampled) == 1 &&
                        result->sources.size() == 1 && result->sources[0].producer,
                    "Missing or ambiguous color export");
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
            render::SceneViewRequest request{.view = view, .includeGraphDiagnostics = observe};
#if defined(SCENE_MESH_COLOR)
            request.mesh.emplace();
#endif
            auto frame = Take(session.SubmitView(request));
            const auto& pub = frame.publication;
            ++sequence;
            Require(pub.sequence == sequence && pub.sceneId == initial.sceneId &&
                        pub.revision == initial.acceptedRevision &&
                        session.GetState().sequence == sequence &&
                        frame.mesh.has_value() == request.mesh.has_value() &&
                        frame.raster.geometryUploads == (sequence == 1) &&
                        (sequence == 1 || !pub.uploadBytes),
                    "Changing a pass changed the published scene");
            if (frame.mesh)
            {
                const auto& receipt = *frame.mesh;
                // Two sections per square. No capped list, independent observation or Direct fallback.
                constexpr uint32_t kSections = 2 * 2;
                Require(receipt.capacity == kSections && !receipt.mayTruncate &&
                            receipt.frustumCulling && receipt.indirectDraws == 1 &&
                            !frame.raster.draws && !frame.raster.triangles &&
                            frame.geometryWorkStatus ==
                                render::GeometryWorkObservationStatus::None &&
                            pub.probeStatus == render::SceneProbeStatus::None &&
                            std::holds_alternative<std::monostate>(frame.workCapture),
                        "Unexpected Mesh selection or observation");
                std::cout << "mesh sequence=" << sequence << " capacity=" << receipt.capacity
                          << " indirect=" << receipt.indirectDraws
                          << " direct=" << frame.raster.draws
                          << " triangles=" << frame.raster.triangles
                          << " light=" << view.directionalLight.has_value()
                          << " truncated=" << receipt.mayTruncate
                          << " culling=" << receipt.frustumCulling << '\n';
            }
            else
            {
                Require(frame.raster.draws == 4 && frame.raster.triangles == 4,
                        "Expected the Direct square draws");
            }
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
