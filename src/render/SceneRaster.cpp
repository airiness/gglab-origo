#include "SceneRaster.h"
#include "SceneShaderTarget.h"
#include "SceneVisibility.h"

#include <SceneShaders/Composite.h>
#include <SceneShaders/Geometry.h>
#include <SceneShaders/MeshVisibility.h>
#include <SceneShaders/ResolveVisibility.h>

#include <origo/core/Bytes.h>
#include <origo/core/DevAssert.h>
#include <origo/rhi/Device.h>
#include <origo/shader/BindlessAbi.h>
#include <origo/shader/ShaderContainer.h>

#include <glm/geometric.hpp>

#include <algorithm>
#include <cmath>
#include <limits>

namespace origo::render
{
    std::optional<rhi::Scissor> FitScene(rhi::Extent2D source, rhi::Extent2D target)
    {
        if (!source.width || !source.height || target.width < source.width ||
            target.height < source.height)
        {
            return std::nullopt;
        }
        if (source == target)
        {
            return rhi::Scissor{0, 0, source.width, source.height};
        }
        auto [width, height] = target;
        const auto byWidth = uint64_t{width} * source.height;
        const auto byHeight = uint64_t{height} * source.width;
        // Only narrow the limiting quotient. It fits the corresponding target axis.
        if (byWidth <= byHeight)
        {
            height = static_cast<uint32_t>(byWidth / source.width);
        }
        else
        {
            width = static_cast<uint32_t>(byHeight / source.height);
        }
        return rhi::Scissor{(target.width - width) / 2, (target.height - height) / 2, width,
                            height};
    }

    SceneColor::SceneColor(std::shared_ptr<detail::SceneColorStorage> storage)
        : m_Storage(std::move(storage))
    {
    }

    uint64_t SceneColor::GetContentRevision() const
    {
        if (!m_Storage)
        {
            return 0;
        }
        const auto& ranges = m_Storage->imported.GetSnapshot().ranges;
        return ranges.empty() ? 0 : ranges.front().contentRevision.value_or(0);
    }
}

namespace origo::render::detail
{
    namespace
    {
        namespace rg = rendergraph;
        constexpr auto kVertex = rhi::PipelineStage::VertexShader;
        constexpr rg::AccessUse kSampleColor{rg::Usage::Sampled,
                                             rhi::PipelineStage::FragmentShader};
        constexpr auto kGeometryFormat = rhi::TextureFormat::Rgba8Unorm;
        static_assert(sizeof(SceneAbi::GeometryDrawIndices) <=
                      shader::bindless::kPushDataSizeBytes);
        static_assert(sizeof(SceneAbi::CompositeIndices) <= shader::bindless::kPushDataSizeBytes);
        constexpr std::array kOutputFormats{
            rhi::TextureFormat::Rgba8Unorm, rhi::TextureFormat::Bgra8Unorm,
            rhi::TextureFormat::Rgba8Srgb, rhi::TextureFormat::Bgra8Srgb};

        struct RasterProgram
        {
            rhi::PipelineShader first;
            rhi::PipelineShader fragment;
        };

        std::variant<RasterProgram, rhi::RhiError>
        LoadProgram(SceneShaderTarget target, std::span<const std::byte> bytes,
                    shader::ShaderIdentity identity, uint64_t variant, uint32_t passBytes,
                    uint32_t pushBytes,
                    shader::ShaderStage firstStage = shader::ShaderStage::Vertex)
        {
            const auto invalid = [](const shader::ContainerError& error)
            {
                return rhi::RhiError{"load scene raster shader",
                                     std::string(shader::DescribeContainerError(error)),
                                     {},
                                     rhi::RhiErrorKind::InvalidUsage};
            };
            const auto container = shader::ShaderContainer::Open(bytes);
            if (const auto* error = std::get_if<shader::ContainerError>(&container))
            {
                return invalid(*error);
            }
            const auto& file = std::get<shader::ShaderContainer>(container);
            const auto first = file.FindEntry(identity, target.MakeKey(variant, firstStage));
            const auto fragment =
                file.FindEntry(identity, target.MakeKey(variant, shader::ShaderStage::Fragment));
            if (const auto* error = std::get_if<shader::ContainerError>(&first))
            {
                return invalid(*error);
            }
            if (const auto* error = std::get_if<shader::ContainerError>(&fragment))
            {
                return invalid(*error);
            }
            if (firstStage == shader::ShaderStage::Mesh)
            {
                const auto& entry = std::get<shader::ShaderEntry>(first);
                const auto& pixel = std::get<shader::ShaderEntry>(fragment);
                if (entry.threadGroupSize != std::array{SceneAbi::kMeshTrianglesPerGroup, 1u, 1u} ||
                    entry.maxOutputVertices != SceneAbi::kMeshVerticesPerGroup ||
                    entry.maxOutputPrimitives != SceneAbi::kMeshTrianglesPerGroup ||
                    entry.passSizeBytes != passBytes || entry.pushSizeBytes != pushBytes ||
                    pixel.passSizeBytes != passBytes || pixel.pushSizeBytes != pushBytes)
                {
                    return rhi::RhiError{"load mesh visibility",
                                         "unexpected mesh output bounds or binding layout",
                                         {},
                                         rhi::RhiErrorKind::InvalidUsage};
                }
            }
            return RasterProgram{
                target.DescribeStage(std::get<shader::ShaderEntry>(first), passBytes, pushBytes),
                target.DescribeStage(std::get<shader::ShaderEntry>(fragment), passBytes,
                                     pushBytes)};
        }

        rhi::DrawArguments DrawArguments(rhi::Extent2D extent, uint32_t count)
        {
            return {.vertexCount = count,
                    .viewport = {0, 0, static_cast<float>(extent.width),
                                 static_cast<float>(extent.height)},
                    .scissor = {0, 0, extent.width, extent.height}};
        }

        using NormalColumns = std::array<shader::SharedVector<float, 4>, 3>;

        std::optional<NormalColumns> EncodeNormalMatrix(const glm::mat4& transform)
        {
            const glm::dvec3 x{transform[0]};
            const glm::dvec3 y{transform[1]};
            const glm::dvec3 z{transform[2]};
            const std::array cofactors{glm::cross(y, z), glm::cross(z, x), glm::cross(x, y)};
            const double determinant = glm::dot(x, cofactors[0]);
            if (determinant == 0 || !std::isfinite(determinant))
            {
                return std::nullopt;
            }
            const auto maxComponent = [](glm::dvec3 v)
            { return std::max({std::abs(v.x), std::abs(v.y), std::abs(v.z)}); };
            const double maxLinear = std::max({maxComponent(x), maxComponent(y), maxComponent(z)});
            const double maxCofactor =
                std::max({maxComponent(cofactors[0]), maxComponent(cofactors[1]),
                          maxComponent(cofactors[2])});
            const double maxInverse = maxCofactor / std::abs(determinant);
            // Require margin for FP32 rounding in the matrix-vector product. RenderScene accepts
            // a wider class of invertible affine transforms for the unlit path.
            constexpr double kMaxCondition = 1.0 / (64.0 * std::numeric_limits<float>::epsilon());
            if (maxInverse > std::numeric_limits<float>::max() ||
                maxLinear * maxInverse > kMaxCondition)
            {
                return std::nullopt;
            }
            // A common positive scale preserves the inverse-transpose direction. Keep the
            // determinant sign for mirrored instances and bound the largest coefficient by one.
            const double signedScale = std::copysign(1.0, determinant) / maxCofactor;
            NormalColumns result{};
            for (size_t i = 0; i < result.size(); ++i)
            {
                const glm::vec3 column(cofactors[i] * signedScale);
                result[i] = {{column.x, column.y, column.z, 0}};
            }
            return result;
        }

    }

    SceneColorStorage::SceneColorStorage(rhi::TextureDesc description, rhi::OwnedTexture owned)
        : desc(std::move(description)), texture(std::move(owned)), imported(texture.GetHandle())
    {
    }

    std::optional<rhi::RhiError> MeshPrograms::CreateRaster(rhi::Device& device,
                                                            const SceneMeshShaders& shaders)
    {
        using namespace shader::ids::SceneShaders;
        constexpr auto passBytes = sizeof(SceneAbi::SceneViewConstants);
        constexpr auto drawBytes = sizeof(SceneAbi::MeshDrawIndices);
        constexpr auto resolveBytes = sizeof(SceneAbi::ResolveVisibilityIndices);
        static_assert(MeshVisibility::kDefaultMeshPassSizeBytes == passBytes &&
                      MeshVisibility::kDefaultMeshPushSizeBytes == drawBytes);
        static_assert(ResolveVisibility::kDefaultVertexPassSizeBytes == passBytes &&
                      ResolveVisibility::kDefaultVertexPushSizeBytes == resolveBytes);
        const auto target = GetSceneShaderTarget(device.GetBindlessInfo()->strategy);
        const auto raster = LoadProgram(
            target, shaders.visibility,
            {MeshVisibility::kProgramId, MeshVisibility::kLayoutSignature},
            MeshVisibility::kDefaultVariantId, passBytes, drawBytes, shader::ShaderStage::Mesh);
        if (const auto* error = std::get_if<rhi::RhiError>(&raster))
        {
            return *error;
        }
        const auto color =
            LoadProgram(target, shaders.resolve,
                        {ResolveVisibility::kProgramId, ResolveVisibility::kLayoutSignature},
                        ResolveVisibility::kDefaultVariantId, passBytes, resolveBytes);
        if (const auto* error = std::get_if<rhi::RhiError>(&color))
        {
            return *error;
        }
        const auto& draw = std::get<RasterProgram>(raster);
        auto mesh = device.CreateMeshPipeline({draw.first,
                                               draw.fragment,
                                               {SceneAbi::kMeshTrianglesPerGroup, 1, 1},
                                               SceneAbi::kMeshVerticesPerGroup,
                                               SceneAbi::kMeshTrianglesPerGroup,
                                               kGeometryFormat,
                                               rhi::CullMode::None,
                                               rhi::TextureFormat::D32Float});
        if (auto* error = std::get_if<rhi::RhiError>(&mesh))
        {
            return std::move(*error);
        }
        const auto& shade = std::get<RasterProgram>(color);
        auto graphics =
            device.CreateGraphicsPipeline({shade.first, shade.fragment, kGeometryFormat});
        if (auto* error = std::get_if<rhi::RhiError>(&graphics))
        {
            return std::move(*error);
        }
        visibility = std::get<rhi::OwnedMeshPipeline>(std::move(mesh));
        resolve = std::get<rhi::OwnedGraphicsPipeline>(std::move(graphics));
        return {};
    }

    std::variant<std::unique_ptr<SceneRaster>, rhi::RhiError>
    SceneRaster::Create(rhi::Device& device, const SceneShaderArtifacts& artifacts)
    {
        const auto bindless = device.GetBindlessInfo();
        ORIGO_DEV_ASSERT(bindless);
        const auto target = GetSceneShaderTarget(bindless->strategy);
        using namespace shader::ids::SceneShaders;
        const auto geometry = LoadProgram(
            target, artifacts.geometry, {Geometry::kProgramId, Geometry::kLayoutSignature},
            Geometry::kDefaultVariantId, sizeof(SceneAbi::SceneViewConstants),
            sizeof(SceneAbi::GeometryDrawIndices));
        if (const auto* error = std::get_if<rhi::RhiError>(&geometry))
        {
            return *error;
        }
        const auto composite = LoadProgram(
            target, artifacts.composite, {Composite::kProgramId, Composite::kLayoutSignature},
            Composite::kDefaultVariantId, 0, sizeof(SceneAbi::CompositeIndices));
        if (const auto* error = std::get_if<rhi::RhiError>(&composite))
        {
            return *error;
        }
        auto raster = std::unique_ptr<SceneRaster>(new SceneRaster(device));
        const auto& geometryProgram = std::get<RasterProgram>(geometry);
        auto pipeline = device.CreateGraphicsPipeline(
            {geometryProgram.first, geometryProgram.fragment, kGeometryFormat, rhi::CullMode::None,
             rhi::TextureFormat::D32Float});
        if (auto* error = std::get_if<rhi::RhiError>(&pipeline))
        {
            return std::move(*error);
        }
        raster->m_GeometryPipeline = std::get<rhi::OwnedGraphicsPipeline>(std::move(pipeline));
        const auto& compositeProgram = std::get<RasterProgram>(composite);
        for (size_t index = 0; index < kOutputFormats.size(); ++index)
        {
            pipeline = device.CreateGraphicsPipeline({compositeProgram.first,
                                                      compositeProgram.fragment,
                                                      kOutputFormats[index],
                                                      rhi::CullMode::None,
                                                      {}});
            if (auto* error = std::get_if<rhi::RhiError>(&pipeline))
            {
                return std::move(*error);
            }
            raster->m_CompositePipelines[index] =
                std::get<rhi::OwnedGraphicsPipeline>(std::move(pipeline));
        }
        return raster;
    }

    std::variant<std::shared_ptr<SceneColorStorage>, SceneError, rhi::RhiError>
    SceneRaster::AcquireColor(rhi::Extent2D extent)
    {
        for (auto& slot : m_Colors)
        {
            if (slot && slot.use_count() != 1)
            {
                continue;
            }
            if (slot && slot->imported.GetLastUse())
            {
                const auto completed =
                    m_Device.GetGraphicsQueue().Query(*slot->imported.GetLastUse());
                if (const auto* error = std::get_if<rhi::RhiError>(&completed))
                {
                    return *error;
                }
                if (std::get<rhi::CompletionStatus>(completed) != rhi::CompletionStatus::Completed)
                {
                    continue;
                }
            }
            if (!slot || rhi::GetMipExtent(slot->desc, 0) != extent)
            {
                rhi::TextureDesc desc{
                    extent.width, extent.height, kGeometryFormat,
                    rhi::TextureUsage::ColorAttachment | rhi::TextureUsage::Sampled, "Scene Color"};
                auto texture = m_Device.CreateTexture(desc);
                if (auto* error = std::get_if<rhi::RhiError>(&texture))
                {
                    return std::move(*error);
                }
                slot = std::make_shared<SceneColorStorage>(
                    std::move(desc), std::get<rhi::OwnedTexture>(std::move(texture)));
            }
            return slot;
        }
        return SceneError{SceneErrorKind::InUse, "acquire scene color", "colorSlots"};
    }

    std::variant<std::monostate, SceneError, rhi::RhiError>
    SceneRaster::AddPass(Frame& frame, rg::Graph& graph, std::vector<rg::ImportBinding>& imports,
                         ScenePasses& passes, const PreparedSceneView& prepared,
                         std::span<const RasterInstance> instances,
                         const std::optional<GeometrySource>& geometry,
                         [[maybe_unused]] uint64_t* sectionVisits, const MeshPrograms* mesh,
                         const MeshDrawBatch* batch)
    {
        const auto& view = prepared.GetView();
        const auto extent = view.extent;
        if (view.colorPass == rhi::GraphicsPipelineHandle{})
        {
            return SceneError{SceneErrorKind::InvalidScene, "prepare scene color", "colorPass"};
        }
        std::vector<NormalColumns> normalMatrices;
        if (view.directionalLight)
        {
            normalMatrices.reserve(instances.size());
            for (const auto& instance : instances)
            {
                if (!instance.hasNormals)
                {
                    return SceneError{SceneErrorKind::InvalidGeometry, "prepare lit view",
                                      "geometryNormals", instance.id};
                }
                const auto matrix = EncodeNormalMatrix(instance.objectToWorld);
                if (!matrix)
                {
                    return SceneError{SceneErrorKind::InvalidTransform, "prepare lit view",
                                      "normalMatrix", instance.id};
                }
                normalMatrices.push_back(*matrix);
            }
        }
        auto color = AcquireColor(extent);
        if (const auto* error = std::get_if<SceneError>(&color))
        {
            return *error;
        }
        if (auto* error = std::get_if<rhi::RhiError>(&color))
        {
            return std::move(*error);
        }
        frame.color = std::get<std::shared_ptr<SceneColorStorage>>(std::move(color));
        auto& image = *frame.color;
        const auto colorInput = graph.ImportTexture(image.desc.debugName, image.texture.GetHandle(),
                                                    image.desc, image.imported.GetSnapshot());
        rg::AddImportBinding(imports, {colorInput.GetResourceIndex(), image.imported});
        // Either producer writes directly into the lease unless an application pass samples it.
        const auto exportColor = [&](rg::TextureVersion produced)
        {
            auto finalColor = produced;
            if (view.colorPass)
            {
                const auto process = graph.AddPass("Process scene color", rg::PassKind::Graphics);
                const auto sampled =
                    graph.Read(process, produced, kSampleColor, rg::TextureRange{});
                const auto processed = graph.UseAttachment(process, colorInput, {}, {});
                const std::array bindings{
                    rg::ViewBinding{sampled, rhi::DescriptorKind::SampledTexture, 0}};
                passes.Add(bindings.size(),
                           {process, rg::GraphicsCallback{
                                         [bindings, extent, color = processed.token,
                                          pipeline = *view.colorPass](rg::GraphicsContext& commands)
                                         {
                                             const uint32_t index = 0;
                                             static_cast<void>(commands.Draw(
                                                 color, pipeline, DrawArguments(extent, 3),
                                                 {.push = core::Bytes(index), .views = bindings},
                                                 "Process scene color"));
                                         }}});
                finalColor = processed.version;
            }
            graph.Export(finalColor, kSampleColor, {});
        };
        if (mesh)
        {
            if (batch && (&batch->graph != &graph || &batch->view != &prepared))
            {
                return SceneError{SceneErrorKind::InvalidScene, "draw mesh", "meshBatch"};
            }
            const auto target =
                view.colorPass ? graph.CreateTexture("Geometry Color", image.desc) : colorInput;
            const auto output =
                AddVisibilityPasses(graph, passes, prepared, batch, mesh->visibility.GetHandle(),
                                    mesh->resolve.GetHandle(), target);
            exportColor(output.color.version);
            return std::monostate{};
        }
        const auto depth = graph.CreateTexture("Scene Depth", {extent.width, extent.height,
                                                               rhi::TextureFormat::D32Float,
                                                               rhi::TextureUsage::DepthAttachment});
        const auto drawTarget =
            view.colorPass ? graph.CreateTexture("Geometry Color", image.desc) : colorInput;
        const auto pass = graph.AddPass("Geometry Pass", rg::PassKind::Graphics);
        const auto output =
            graph.UseAttachment(pass, drawTarget, {}, {.clearColor = view.clearColor});
        static_cast<void>(graph.UseAttachment(pass, depth, {rg::TextureAspect::Depth},
                                              {.store = rhi::AttachmentStoreOp::Discard}));
        exportColor(output.version);
        if (instances.empty())
        {
            return std::monostate{};
        }

        const auto rootCommand =
            prepared.Read(graph, pass, kVertex | rhi::PipelineStage::FragmentShader, kVertex);
        const auto geometryRead = graph.Read(pass, geometry->version,
                                             {rg::Usage::ShaderResource, kVertex}, geometry->range);
        const std::array bindings{rg::ViewBinding{
            geometryRead, rhi::DescriptorKind::RawBufferSrv,
            offsetof(SceneAbi::GeometryDrawIndices, geometryData), geometry->range}};
        struct Draw
        {
            SceneAbi::GeometryDrawIndices indices;
            rhi::DrawArguments arguments;
        };
        std::vector<Draw> draws;
        constexpr NormalColumns kUnlit{};
        for (size_t i = 0; i < instances.size(); ++i)
        {
            const auto& instance = instances[i];
            const auto& normal = view.directionalLight ? normalMatrices[i] : kUnlit;
            for (uint32_t sectionIndex = 0; sectionIndex < instance.sections.size(); ++sectionIndex)
            {
                const auto& section = instance.sections[sectionIndex];
#if !defined(ORIGO_DISABLE_PROFILING)
                if (sectionVisits)
                {
                    ++*sectionVisits;
                }
#endif
                // The shader vertex ID starts at zero for each direct draw.
                draws.push_back(
                    {{.instanceSlot = instance.id.GetSlot(),
                      .sectionIndex = sectionIndex,
                      .firstIndex = SceneAbi::kTriangleCorners * section.firstTriangle,
                      .normalToWorldX = normal[0],
                      .normalToWorldY = normal[1],
                      .normalToWorldZ = normal[2]},
                     DrawArguments(extent, SceneAbi::kTriangleCorners * section.triangleCount)});
                frame.stats.triangles += section.triangleCount;
            }
        }
        frame.stats.draws = draws.size();
        using Indices = SceneAbi::GeometryDrawIndices;
        namespace program = shader::ids::SceneShaders::Geometry;
        static constexpr std::array fields{
            rg::PushField{"geometryData", offsetof(Indices, geometryData), rg::PushFieldKind::View},
            rg::PushField{"instanceSlot", offsetof(Indices, instanceSlot),
                          rg::PushFieldKind::Uint32},
            rg::PushField{"sectionIndex", offsetof(Indices, sectionIndex),
                          rg::PushFieldKind::Uint32},
            rg::PushField{"firstIndex", offsetof(Indices, firstIndex), rg::PushFieldKind::Uint32}};
        static constexpr rg::ShaderInputLayout layout{program::kProgramId,
                                                      program::kDefaultVariantId, fields};
        passes.Add(
            bindings.size(),
            {pass, rg::GraphicsCallback{
                       [draws = std::move(draws), bindings, rootCommand, color = output.token,
                        pipeline = m_GeometryPipeline.GetHandle()](rg::GraphicsContext& commands)
                       {
                           for (const auto& draw : draws)
                           {
                               if (rootCommand.Draw(commands, color, pipeline, draw.arguments,
                                                    core::Bytes(draw.indices), bindings, layout))
                               {
                                   break;
                               }
                           }
                       }}});
        return std::monostate{};
    }

    std::variant<SceneCompositeResult, SceneError>
    SceneRaster::AddCompositePass(rg::Graph& graph, std::vector<rg::ImportBinding>& imports,
                                  std::vector<rg::PassCallback>& callbacks, SceneColor& color,
                                  const SceneOutputTarget& target)
    {
        constexpr auto operation = "add scene composite";
        if (!color.m_Storage || color.m_Staged ||
            std::ranges::find(m_Colors, color.m_Storage) == m_Colors.end())
        {
            return SceneError{SceneErrorKind::InvalidScene, operation, "sceneColor"};
        }
        auto& source = *color.m_Storage;
        const auto format = std::ranges::find(kOutputFormats, target.format);
        const bool srgb = target.format == rhi::TextureFormat::Rgba8Srgb ||
                          target.format == rhi::TextureFormat::Bgra8Srgb;
        const auto extent = rhi::GetMipExtent(source.desc, 0);
        const auto image = FitScene(extent, target.extent);
        if (!image || target.fitSource.value_or(target.extent) != extent ||
            format == kOutputFormats.end() ||
            (target.encoding != SceneOutputEncoding::Linear &&
             target.encoding != SceneOutputEncoding::Srgb) ||
            (srgb && target.encoding != SceneOutputEncoding::Srgb))
        {
            return SceneError{SceneErrorKind::InvalidScene, operation, "outputTarget"};
        }
        const uint32_t encodeSrgb = target.encoding == SceneOutputEncoding::Srgb && !srgb ? 1u : 0u;
        const auto input = graph.ImportTexture(source.desc.debugName, source.texture.GetHandle(),
                                               source.desc, source.imported.GetSnapshot());
        const rg::ImportBinding sceneColor{input.GetResourceIndex(), source.imported};
        rg::AddImportBinding(imports, sceneColor);
        const auto pass = graph.AddPass("Composite scene color", rg::PassKind::Graphics);
        const auto sampled = graph.Read(pass, input, kSampleColor, rg::TextureRange{});
        const auto output = graph.UseAttachment(pass, target.version, {}, {});
        const auto pipeline =
            m_CompositePipelines[static_cast<size_t>(format - kOutputFormats.begin())].GetHandle();
        callbacks.push_back(
            {pass,
             rg::GraphicsCallback{
                 [=](rg::GraphicsContext& commands)
                 {
                     SceneAbi::CompositeIndices push{.encodeSrgb = encodeSrgb};
                     if (extent != target.extent)
                     {
                         push.sourceWidth = extent.width;
                         push.sourceHeight = extent.height;
                         push.left = image->x;
                         push.top = image->y;
                         push.width = image->width;
                         push.height = image->height;
                     }
                     const rg::ViewBinding binding{sampled, rhi::DescriptorKind::SampledTexture,
                                                   offsetof(SceneAbi::CompositeIndices, color)};
                     static_cast<void>(
                         commands.Draw(output.token, pipeline, DrawArguments(target.extent, 3),
                                       {.push = core::Bytes(push), .views = std::span{&binding, 1}},
                                       "Composite scene color"));
                 }}});
        color.m_Staged = true;
        return SceneCompositeResult{output, sceneColor};
    }

    std::optional<rhi::SyncPoint> SceneRaster::GetLastColorUse() const
    {
        std::optional<rhi::SyncPoint> last;
        for (const auto& slot : m_Colors)
        {
            const auto use = slot ? slot->imported.GetLastUse() : std::nullopt;
            if (use && (!last || use->GetValue() > last->GetValue()))
            {
                last = use;
            }
        }
        return last;
    }

    bool SceneRaster::HasColorLease() const
    {
        return std::ranges::any_of(m_Colors,
                                   [](const auto& color) { return color.use_count() > 1; });
    }
}
