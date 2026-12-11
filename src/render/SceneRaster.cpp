#include "SceneRaster.h"

#include <SceneShaders/Composite.h>
#include <SceneShaders/Geometry.h>

#include <origo/core/CheckedArithmetic.h>
#include <origo/core/DevAssert.h>
#include <origo/rhi/Device.h>
#include <origo/shader/BindlessAbi.h>
#include <origo/shader/ShaderContainer.h>

#include <glm/geometric.hpp>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>
#include <numbers>

namespace origo::render
{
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
        constexpr std::array kOutputFormats{
            rhi::TextureFormat::Rgba8Unorm, rhi::TextureFormat::Bgra8Unorm,
            rhi::TextureFormat::Rgba8Srgb, rhi::TextureFormat::Bgra8Srgb};

        template <typename T> auto Bytes(const T& value)
        {
            return std::as_bytes(std::span{&value, 1});
        }

        struct RasterProgram
        {
            rhi::PipelineShader vertex;
            rhi::PipelineShader fragment;
        };

        std::variant<RasterProgram, rhi::RhiError> LoadProgram(rhi::BindlessStrategy strategy,
                                                               std::span<const std::byte> bytes,
                                                               shader::ShaderIdentity identity,
                                                               uint64_t variant, uint32_t passBytes,
                                                               uint32_t pushBytes)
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
            const bool vulkan = strategy == rhi::BindlessStrategy::VulkanMutableV1;
            const auto& file = std::get<shader::ShaderContainer>(container);
            const auto find = [&](shader::ShaderStage stage)
            {
                return file.FindEntry(identity, {vulkan ? shader::TargetProfile::VulkanSpirv16
                                                        : shader::TargetProfile::D3d12Sm66,
                                                 vulkan ? shader::BindingStrategy::VulkanMutableV1
                                                        : shader::BindingStrategy::D3d12DirectV1,
                                                 variant, stage});
            };
            const auto vertex = find(shader::ShaderStage::Vertex);
            const auto fragment = find(shader::ShaderStage::Fragment);
            if (const auto* error = std::get_if<shader::ContainerError>(&vertex))
            {
                return invalid(*error);
            }
            if (const auto* error = std::get_if<shader::ContainerError>(&fragment))
            {
                return invalid(*error);
            }
            const auto make = [&](const shader::ShaderEntry& entry, rhi::ShaderStage stage)
            {
                return rhi::PipelineShader{
                    stage,
                    vulkan ? rhi::ShaderProfile::VulkanSpirv16 : rhi::ShaderProfile::D3d12Sm66,
                    strategy,
                    entry.entryPoint,
                    entry.bytecode,
                    passBytes,
                    pushBytes};
            };
            return RasterProgram{
                make(std::get<shader::ShaderEntry>(vertex), rhi::ShaderStage::Vertex),
                make(std::get<shader::ShaderEntry>(fragment), rhi::ShaderStage::Fragment)};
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

        std::optional<SceneError> EncodeLight(SceneAbi::SceneViewConstants& constants,
                                              const SceneDirectionalLight& light)
        {
            if (!math::IsFinite(light.towardLight) || light.towardLight == glm::vec3(0))
            {
                return SceneError{SceneErrorKind::InvalidScene, "prepare view", "lightDirection"};
            }
            if (!std::isfinite(light.ambient) || !std::isfinite(light.intensity) ||
                light.ambient < 0 || light.intensity < 0 ||
                static_cast<double>(light.ambient) + light.intensity >
                    std::numeric_limits<float>::max())
            {
                return SceneError{SceneErrorKind::InvalidScene, "prepare view", "lightIntensity"};
            }
            const glm::vec3 direction(glm::normalize(glm::dvec3(light.towardLight)));
            constants.lightDirectionIntensity = {
                {direction.x, direction.y, direction.z, light.intensity}};
            constants.ambientLight = light.ambient;
            constants.lightEnabled = 1;
            return {};
        }

        std::vector<std::byte> PackMesh(const GeometryData& data, const GeometryLayout& layout)
        {
            std::vector<std::byte> bytes(static_cast<size_t>(layout.sizeBytes));
            const auto packVectors =
                [&](std::span<const glm::vec3> vectors, uint32_t offset, bool normalize)
            {
                auto* destination = bytes.data() + offset;
                for (const auto& input : vectors)
                {
                    // Normalize normals in FP64 so any accepted finite nonzero FP32 input
                    // has unit length before GPU rounding or flush-to-zero.
                    const auto v = normalize ? glm::vec3(glm::normalize(glm::dvec3(input))) : input;
                    const float components[]{v.x, v.y, v.z};
                    std::memcpy(destination, components, sizeof(components));
                    destination += sizeof(components);
                }
            };
            packVectors(data.positions, 0, false);
            const auto indices = std::as_bytes(std::span{data.triangleIndices});
            std::memcpy(bytes.data() + layout.indexOffsetBytes, indices.data(), indices.size());
            packVectors(data.normals, layout.normalOffsetBytes, true);
            return bytes;
        }
    }

    SceneColorStorage::SceneColorStorage(rhi::TextureDesc description, rhi::OwnedTexture owned)
        : desc(std::move(description)), texture(std::move(owned)), imported(texture.GetHandle())
    {
    }

    SceneRaster::Buffer::Buffer(rhi::BufferDesc description, rhi::OwnedBuffer buffer)
        : desc(std::move(description)), owner(std::move(buffer)), imported(owner.GetHandle())
    {
    }

    SceneRaster::Mesh::Mesh(GeometryId identity, rhi::BufferDesc desc, rhi::OwnedBuffer owner)
        : id(identity), buffer(std::move(desc), std::move(owner))
    {
    }

    rg::BufferVersion SceneRaster::Buffer::Import(rg::Graph& graph,
                                                  std::vector<rg::ImportBinding>& imports)
    {
        const auto version =
            graph.ImportBuffer(desc.debugName, owner.GetHandle(), desc, imported.GetSnapshot());
        rg::AddImportBinding(imports, {version.GetResourceIndex(), imported});
        return version;
    }

    std::variant<std::unique_ptr<SceneRaster>, rhi::RhiError>
    SceneRaster::Create(rhi::Device& device, const SceneShaderArtifacts& artifacts)
    {
        const auto bindless = device.GetBindlessInfo();
        ORIGO_DEV_ASSERT(bindless);
        using namespace shader::ids::SceneShaders;
        const auto geometry = LoadProgram(
            bindless->strategy, artifacts.geometry,
            {Geometry::kProgramId, Geometry::kLayoutSignature}, Geometry::kDefaultVariantId,
            sizeof(SceneAbi::SceneViewConstants), sizeof(SceneAbi::GeometryDrawIndices));
        if (const auto* error = std::get_if<rhi::RhiError>(&geometry))
        {
            return *error;
        }
        const auto composite =
            LoadProgram(bindless->strategy, artifacts.composite,
                        {Composite::kProgramId, Composite::kLayoutSignature},
                        Composite::kDefaultVariantId, 0, sizeof(SceneAbi::CompositeIndices));
        if (const auto* error = std::get_if<rhi::RhiError>(&composite))
        {
            return *error;
        }
        auto raster = std::unique_ptr<SceneRaster>(new SceneRaster(device));
        const auto& geometryProgram = std::get<RasterProgram>(geometry);
        auto pipeline = device.CreateGraphicsPipeline(
            {geometryProgram.vertex, geometryProgram.fragment, kGeometryFormat, rhi::CullMode::None,
             rhi::TextureFormat::D32Float});
        if (auto* error = std::get_if<rhi::RhiError>(&pipeline))
        {
            return std::move(*error);
        }
        raster->m_GeometryPipeline = std::get<rhi::OwnedGraphicsPipeline>(std::move(pipeline));
        const auto& compositeProgram = std::get<RasterProgram>(composite);
        for (size_t index = 0; index < kOutputFormats.size(); ++index)
        {
            pipeline = device.CreateGraphicsPipeline({compositeProgram.vertex,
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

    std::variant<SceneRaster::MeshSource, rhi::RhiError> SceneRaster::PrepareMesh(
        Frame& frame, rg::Graph& graph, std::vector<rg::ImportBinding>& imports,
        std::vector<rg::PassCallback>& callbacks, const RasterInstance& instance)
    {
        const auto stored = std::ranges::find(m_Meshes, instance.geometry, &Mesh::id);
        if (stored != m_Meshes.end())
        {
            return MeshSource{stored->buffer.Import(graph, imports),
                              {0, stored->buffer.desc.sizeBytes}};
        }
        const auto& data = instance.data.get();
        const auto layout = GetGeometryLayout(data);
        if (layout.sizeBytes > m_Device.GetBindlessInfo()->maxStorageRangeBytes ||
            layout.sizeBytes > std::vector<std::byte>{}.max_size())
        {
            return rhi::RhiError{"upload geometry",
                                 "geometry exceeds the byte range of a raw view",
                                 {},
                                 rhi::RhiErrorKind::InvalidUsage};
        }
        rhi::BufferDesc meshDesc{layout.sizeBytes, rhi::MemoryUsage::GpuOnly,
                                 rhi::BufferUsage::CopyDestination | rhi::BufferUsage::ShaderRead,
                                 "Geometry data"};
        auto mesh = m_Device.CreateBuffer(meshDesc);
        if (auto* error = std::get_if<rhi::RhiError>(&mesh))
        {
            return std::move(*error);
        }
        rhi::BufferDesc uploadDesc{layout.sizeBytes, rhi::MemoryUsage::Upload,
                                   rhi::BufferUsage::CopySource, "Geometry upload"};
        auto upload = m_Device.CreateBuffer(uploadDesc);
        if (auto* error = std::get_if<rhi::RhiError>(&upload))
        {
            return std::move(*error);
        }
        auto& staging = frame.uploads.emplace_back(std::move(uploadDesc),
                                                   std::get<rhi::OwnedBuffer>(std::move(upload)));
        if (auto error = staging.imported.WriteBuffer(m_Device, 0, PackMesh(data, layout)))
        {
            return std::move(*error);
        }
        auto& resident = frame.pendingMeshes.emplace_back(
            instance.geometry, std::move(meshDesc), std::get<rhi::OwnedBuffer>(std::move(mesh)));
        const auto pass = graph.AddPass("Upload geometry", rg::PassKind::Copy);
        const rhi::BufferRange range{0, layout.sizeBytes};
        const auto source =
            graph.Read(pass, staging.Import(graph, imports), {rg::Usage::CopySource}, range);
        const auto destination =
            graph.Write(pass, resident.buffer.Import(graph, imports), {rg::Usage::CopyDestination},
                        range, rg::WriteCoverage::FullOverwrite);
        callbacks.push_back(
            {pass, rg::CopyCallback{[=](rg::CopyContext& commands)
                                    {
                                        static_cast<void>(commands.CopyBuffer(
                                            source, destination.token, {0, 0, range.sizeBytes}));
                                    }}});
        graph.Export(destination.version, {rg::Usage::ShaderResource, kVertex}, range);
        ++frame.stats.geometryUploads;
        frame.stats.geometryUploadBytes += layout.sizeBytes;
        return MeshSource{destination.version, range};
    }

    std::variant<std::monostate, SceneError, rhi::RhiError>
    SceneRaster::AddPass(Frame& frame, rg::Graph& graph, std::vector<rg::ImportBinding>& imports,
                         std::vector<rg::PassCallback>& callbacks, const SceneViewDesc& view,
                         std::span<const RasterInstance> instances, const SceneTableViews& views,
                         const std::array<rg::BufferVersion, kSceneTables.size()>& versions,
                         const SceneTableAllocations& tables, uint64_t revision, uint64_t sequence)
    {
        const auto extent = view.extent;
        if (extent.width == 0 || extent.height == 0 || !math::IsFinite(view.worldToView) ||
            !math::IsFinite(view.clearColor) || !(view.verticalFovRadians > 0.0f) ||
            !(view.verticalFovRadians < std::numbers::pi_v<float>) ||
            !std::isfinite(view.nearPlaneMeters) || view.nearPlaneMeters <= 0)
        {
            return SceneError{SceneErrorKind::InvalidScene, "prepare view", "view"};
        }
        const auto worldToClip =
            math::PerspectiveReverseZInfinite(view.verticalFovRadians,
                                              static_cast<float>(extent.width) /
                                                  static_cast<float>(extent.height),
                                              view.nearPlaneMeters) *
            view.worldToView;
        if (!math::IsFinite(worldToClip))
        {
            return SceneError{SceneErrorKind::InvalidScene, "prepare view", "projection"};
        }
        SceneAbi::SceneViewConstants constants{.worldToClip = EncodeMatrix(worldToClip)};
        std::vector<NormalColumns> normalMatrices;
        if (view.directionalLight)
        {
            if (const auto error = EncodeLight(constants, *view.directionalLight))
            {
                return *error;
            }
            normalMatrices.reserve(instances.size());
            for (const auto& instance : instances)
            {
                if (instance.data.get().normals.empty())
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
        const auto depth = graph.CreateTexture("Scene Depth", {extent.width, extent.height,
                                                               rhi::TextureFormat::D32Float,
                                                               rhi::TextureUsage::DepthAttachment});

        // Upload versions are read by the geometry pass in the same graph.
        struct MeshRead
        {
            GeometryId id;
            rg::BufferVersion version;
            rhi::BufferRange range;
            std::optional<rg::AccessToken> read{};
        };
        std::vector<MeshRead> meshes;
        for (const auto& instance : instances)
        {
            if (std::ranges::find(meshes, instance.geometry, &MeshRead::id) != meshes.end())
            {
                continue;
            }
            auto result = PrepareMesh(frame, graph, imports, callbacks, instance);
            if (auto* error = std::get_if<rhi::RhiError>(&result))
            {
                return std::move(*error);
            }
            const auto& source = std::get<MeshSource>(result);
            meshes.push_back({instance.geometry, source.version, source.range});
        }

        const auto pass = graph.AddPass("Geometry Pass", rg::PassKind::Graphics);
        const auto output =
            graph.UseAttachment(pass, colorInput, {}, {.clearColor = view.clearColor});
        static_cast<void>(graph.UseAttachment(pass, depth, {rg::TextureAspect::Depth},
                                              {.store = rhi::AttachmentStoreOp::Discard}));
        graph.Export(output.version, kSampleColor, {});
        if (instances.empty())
        {
            return std::monostate{};
        }

        std::array<uint32_t, kSceneTables.size()> indices{};
        for (size_t i = 0; i < views.size(); ++i)
        {
            indices[i] = views[i].GetIndex().GetValue();
        }
        constants.scene = EncodeSceneRoot(tables, indices, revision, sequence);
        const auto alignment = m_Device.GetBindlessInfo()->constantOffsetAlignmentBytes;
        const auto alignedSize = core::TryAlignUp(sizeof(constants), alignment);
        if (!alignedSize)
        {
            return rhi::RhiError{"prepare view",
                                 "scene view constant buffer size cannot be aligned",
                                 {},
                                 rhi::RhiErrorKind::InvalidUsage};
        }
        const auto sizeBytes = *alignedSize;
        rhi::BufferDesc desc{sizeBytes, rhi::MemoryUsage::Dynamic, rhi::BufferUsage::ConstantBuffer,
                             "Scene View"};
        auto created = m_Device.CreateBuffer(desc);
        if (auto* error = std::get_if<rhi::RhiError>(&created))
        {
            return std::move(*error);
        }
        frame.constants = std::make_unique<Buffer>(std::move(desc),
                                                   std::get<rhi::OwnedBuffer>(std::move(created)));
        auto& buffer = *frame.constants;
        std::vector<std::byte> initial(static_cast<size_t>(sizeBytes));
        std::memcpy(initial.data(), &constants, sizeof(constants));
        if (auto error = buffer.imported.WriteBuffer(m_Device, 0, initial))
        {
            return std::move(*error);
        }
        frame.root.emplace(
            SceneRootBinding({buffer.owner.GetHandle(), buffer.imported, sizeBytes}, views));
        const auto root = frame.root->Import(graph, imports, "Scene View");
        const auto constant = graph.Read(
            pass, root, {rg::Usage::ConstantBuffer, kVertex | rhi::PipelineStage::FragmentShader},
            frame.root->GetSlice());
        const auto tableRead = [&](size_t i)
        {
            return graph.Read(pass, versions[i], {rg::Usage::ShaderResource, kVertex},
                              views[i].GetRange());
        };
        const auto rootCommand =
            frame.root->Bind(constant, {tableRead(0), tableRead(1), tableRead(2), tableRead(3)});
        for (auto& mesh : meshes)
        {
            mesh.read =
                graph.Read(pass, mesh.version, {rg::Usage::ShaderResource, kVertex}, mesh.range);
        }
        struct Draw
        {
            SceneAbi::GeometryDrawIndices indices;
            rg::ViewBinding geometry;
            rhi::DrawArguments arguments;
        };
        std::vector<Draw> draws;
        constexpr NormalColumns kUnlit{};
        for (size_t i = 0; i < instances.size(); ++i)
        {
            const auto& instance = instances[i];
            const auto& normal = view.directionalLight ? normalMatrices[i] : kUnlit;
            const auto mesh = std::ranges::find(meshes, instance.geometry, &MeshRead::id);
            for (uint32_t sectionIndex = 0; sectionIndex < instance.sections.size(); ++sectionIndex)
            {
                const auto& section = instance.sections[sectionIndex];
                // The shader vertex ID starts at zero for each direct draw.
                draws.push_back(
                    {{.instanceSlot = instance.id.GetSlot(),
                      .sectionIndex = sectionIndex,
                      .firstIndex = 3 * section.firstTriangle,
                      .normalToWorldX = normal[0],
                      .normalToWorldY = normal[1],
                      .normalToWorldZ = normal[2]},
                     {*mesh->read, rhi::DescriptorKind::RawBufferSrv,
                      offsetof(SceneAbi::GeometryDrawIndices, geometryData), mesh->range},
                     DrawArguments(extent, 3 * section.triangleCount)});
                frame.stats.triangles += section.triangleCount;
            }
        }
        frame.stats.draws = draws.size();
        callbacks.push_back(
            {pass, rg::GraphicsCallback{
                       [draws = std::move(draws), rootCommand, color = output.token,
                        pipeline = m_GeometryPipeline.GetHandle()](rg::GraphicsContext& commands)
                       {
                           for (const auto& draw : draws)
                           {
                               if (rootCommand.Draw(commands, color, pipeline, draw.arguments,
                                                    Bytes(draw.indices),
                                                    std::span{&draw.geometry, 1}))
                               {
                                   break;
                               }
                           }
                       }}});
        return std::monostate{};
    }

    std::variant<rg::WriteResult<rg::TextureRange>, SceneError>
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
        if (target.extent != rhi::GetMipExtent(source.desc, 0) || format == kOutputFormats.end() ||
            (srgb && target.encoding != SceneOutputEncoding::Srgb))
        {
            return SceneError{SceneErrorKind::InvalidScene, operation, "outputTarget"};
        }
        const auto input = graph.ImportTexture(source.desc.debugName, source.texture.GetHandle(),
                                               source.desc, source.imported.GetSnapshot());
        rg::AddImportBinding(imports, {input.GetResourceIndex(), source.imported});
        const auto pass = graph.AddPass("Composite scene color", rg::PassKind::Graphics);
        const auto sampled = graph.Read(pass, input, kSampleColor, rg::TextureRange{});
        const auto output = graph.UseAttachment(pass, target.version, {}, {});
        const auto pipeline =
            m_CompositePipelines[static_cast<size_t>(format - kOutputFormats.begin())].GetHandle();
        const uint32_t encodeSrgb = target.encoding == SceneOutputEncoding::Srgb && !srgb ? 1u : 0u;
        callbacks.push_back(
            {pass,
             rg::GraphicsCallback{
                 [=](rg::GraphicsContext& commands)
                 {
                     const SceneAbi::CompositeIndices push{.encodeSrgb = encodeSrgb};
                     const rg::ViewBinding binding{sampled, rhi::DescriptorKind::SampledTexture,
                                                   offsetof(SceneAbi::CompositeIndices, color)};
                     static_cast<void>(
                         commands.Draw(output.token, pipeline, DrawArguments(target.extent, 3),
                                       {.push = Bytes(push), .views = std::span{&binding, 1}},
                                       "Composite scene color"));
                 }}});
        color.m_Staged = true;
        return output;
    }

    void SceneRaster::Commit(Frame& frame) noexcept
    {
        m_Meshes.splice(m_Meshes.end(), frame.pendingMeshes);
    }

    void SceneRaster::Retire(uint64_t completed, const std::function<bool(GeometryId)>& isLive)
    {
        std::erase_if(m_Meshes,
                      [&](const Mesh& mesh)
                      {
                          const auto use = mesh.buffer.imported.GetLastUse();
                          return !isLive(mesh.id) && (!use || use->GetValue() <= completed);
                      });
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
