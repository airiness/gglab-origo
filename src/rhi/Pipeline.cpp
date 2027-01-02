#include "RhiImpl.h"

#include <algorithm>
#include <format>

namespace origo::rhi
{
    namespace
    {
        std::string StageName(ShaderStage stage)
        {
            switch (stage)
            {
            case ShaderStage::Vertex:
                return "vertex";
            case ShaderStage::Fragment:
                return "fragment";
            case ShaderStage::Compute:
                return "compute";
            case ShaderStage::Mesh:
                return "mesh";
            }
            return std::to_string(static_cast<int>(stage));
        }

        std::string FormatName(TextureFormat format)
        {
            switch (format)
            {
            case TextureFormat::Rgba8Unorm:
                return "Rgba8Unorm";
            case TextureFormat::Rgba8Srgb:
                return "Rgba8Srgb";
            case TextureFormat::Bgra8Unorm:
                return "Bgra8Unorm";
            case TextureFormat::Bgra8Srgb:
                return "Bgra8Srgb";
            case TextureFormat::D32Float:
                return "D32Float";
            }
            return std::to_string(static_cast<int>(format));
        }

        std::optional<std::string> CheckShader(const PipelineShader& shader, ShaderStage stage,
                                               const BindlessInfo& info)
        {
            if (shader.stage != stage)
            {
                return std::format("expected {} stage, got {}", StageName(stage),
                                   StageName(shader.stage));
            }
            const auto profile = info.strategy == BindlessStrategy::VulkanMutableV1
                                     ? ShaderProfile::VulkanSpirv16
                                     : ShaderProfile::D3d12Sm66;
            if (shader.profile != profile)
            {
                const auto name = [](ShaderProfile value) -> std::string
                {
                    switch (value)
                    {
                    case ShaderProfile::VulkanSpirv16:
                        return "VulkanSpirv16";
                    case ShaderProfile::D3d12Sm66:
                        return "D3d12Sm66";
                    }
                    return std::to_string(static_cast<int>(value));
                };
                return std::format("{} profile expected {}, got {}", StageName(stage),
                                   name(profile), name(shader.profile));
            }
            if (shader.binding != info.strategy)
            {
                const auto name = [](BindlessStrategy value) -> std::string
                {
                    switch (value)
                    {
                    case BindlessStrategy::VulkanMutableV1:
                        return "VulkanMutableV1";
                    case BindlessStrategy::D3d12DirectV1:
                        return "D3d12DirectV1";
                    }
                    return std::to_string(static_cast<int>(value));
                };
                return std::format("{} binding expected {}, got {}", StageName(stage),
                                   name(info.strategy), name(shader.binding));
            }
            if (shader.entryPoint.empty())
            {
                return std::format("{} entry point is empty", StageName(stage));
            }
            if (shader.entryPoint.find('\0') != std::string_view::npos)
            {
                return std::format("{} entry point contains a null byte", StageName(stage));
            }
            if (shader.bytecode.empty())
            {
                return std::format("{} bytecode is empty", StageName(stage));
            }
            if (profile == ShaderProfile::VulkanSpirv16 &&
                shader.bytecode.size() % sizeof(uint32_t))
            {
                return std::format("{} SPIR-V bytecode expected a multiple of {} bytes, got {}",
                                   StageName(stage), sizeof(uint32_t), shader.bytecode.size());
            }
            constexpr uint32_t kPassAlignmentBytes = 16;
            const auto maxPass = std::min<uint64_t>(shader::bindless::kMaxPassConstantBytes,
                                                    info.maxConstantRangeBytes);
            if (shader.passSizeBytes % kPassAlignmentBytes || shader.passSizeBytes > maxPass)
            {
                return std::format(
                    "{} pass constants expected a multiple of {} bytes up to {}, got {}",
                    StageName(stage), kPassAlignmentBytes, maxPass, shader.passSizeBytes);
            }
            if (shader.pushSizeBytes % sizeof(uint32_t) ||
                shader.pushSizeBytes > shader::bindless::kPushDataSizeBytes)
            {
                return std::format(
                    "{} push constants expected a multiple of {} bytes up to {}, got {}",
                    StageName(stage), sizeof(uint32_t), shader::bindless::kPushDataSizeBytes,
                    shader.pushSizeBytes);
            }
            return {};
        }

        bool Compatible(uint32_t a, uint32_t b)
        {
            return !a || !b || a == b;
        }

        std::optional<std::string> CheckRasterPipeline(const detail::RasterPipelineDesc& desc,
                                                       ShaderStage firstStage,
                                                       const BindlessInfo& info)
        {
            if (auto error = CheckShader(desc.geometry, firstStage, info))
            {
                return error;
            }
            if (auto error = CheckShader(desc.fragment, ShaderStage::Fragment, info))
            {
                return error;
            }
            if (!Compatible(desc.geometry.passSizeBytes, desc.fragment.passSizeBytes))
            {
                return std::format("pass constants must match ({} {} bytes, fragment {} bytes)",
                                   StageName(firstStage), desc.geometry.passSizeBytes,
                                   desc.fragment.passSizeBytes);
            }
            if (!Compatible(desc.geometry.pushSizeBytes, desc.fragment.pushSizeBytes))
            {
                return std::format("push constants must match ({} {} bytes, fragment {} bytes)",
                                   StageName(firstStage), desc.geometry.pushSizeBytes,
                                   desc.fragment.pushSizeBytes);
            }
            if (desc.cullMode != CullMode::None && desc.cullMode != CullMode::Back)
            {
                return std::format("cull mode expected None or Back, got {}",
                                   static_cast<int>(desc.cullMode));
            }
            if (desc.depthFormat && *desc.depthFormat != TextureFormat::D32Float)
            {
                return std::format("depth format expected D32Float, got {}",
                                   FormatName(*desc.depthFormat));
            }
            if (desc.colorBlend != ColorBlendMode::Opaque &&
                desc.colorBlend != ColorBlendMode::Alpha)
            {
                return std::format("color blend expected Opaque or Alpha, got {}",
                                   static_cast<int>(desc.colorBlend));
            }
            if (desc.colorFormat != TextureFormat::Rgba8Unorm &&
                desc.colorFormat != TextureFormat::Rgba8Srgb &&
                desc.colorFormat != TextureFormat::Bgra8Unorm &&
                desc.colorFormat != TextureFormat::Bgra8Srgb)
            {
                return std::format("color format expected RGBA8 or BGRA8 (UNORM or sRGB), got {}",
                                   FormatName(desc.colorFormat));
            }
            return {};
        }

        template <typename Limits>
        bool FitsGroup(std::array<uint32_t, 3> group, const Limits& limits)
        {
            uint32_t threads = 1;
            for (size_t axis = 0; axis < group.size(); ++axis)
            {
                if (!group[axis] || group[axis] > limits.localSize[axis] ||
                    group[axis] > limits.invocations / threads)
                {
                    return false;
                }
                threads *= group[axis];
            }
            return true;
        }

        template <typename Handle, typename Slot>
        std::variant<Handle, RhiError> Publish(detail::ResourceRegistry<Handle, Slot>& registry,
                                               Slot slot, detail::PipelineResult native)
        {
            if (auto* error = std::get_if<RhiError>(&native))
            {
                return std::move(*error);
            }
            // Reserve only once the native object exists. Failure to reserve releases it locally.
            slot.backend = std::get<std::unique_ptr<detail::PipelineBackend>>(std::move(native));
            const auto index = registry.Reserve();
            if (!index)
            {
                return RhiError{"create pipeline", "pipeline slots are exhausted"};
            }
            return registry.Publish(index, std::move(slot));
        }

        template <typename Handle>
        std::variant<Handle, RhiError> CreateRasterPipeline(
            detail::ResourceRegistry<Handle, detail::GraphicsPipelineSlot>& registry,
            detail::BindlessBackend& backend, const char* operation, ShaderStage firstStage,
            const detail::RasterPipelineDesc& desc)
        {
            if (auto error = CheckRasterPipeline(desc, firstStage, backend.GetInfo()))
            {
                return detail::UsageError(operation, error->c_str());
            }
            detail::GraphicsPipelineSlot slot;
            slot.colorFormat = desc.colorFormat;
            slot.depthFormat = desc.depthFormat;
            slot.colorBlend = desc.colorBlend;
            slot.bindings = {std::max(desc.geometry.passSizeBytes, desc.fragment.passSizeBytes),
                             std::max(desc.geometry.pushSizeBytes, desc.fragment.pushSizeBytes)};
            return Publish(registry, std::move(slot), backend.CreatePipeline(desc));
        }
    }

    std::variant<OwnedGraphicsPipeline, RhiError>
    Device::CreateGraphicsPipeline(const GraphicsPipelineDesc& desc)
    {
        constexpr auto operation = "create graphics pipeline";
        if (auto error = CheckBindless(operation))
        {
            return std::move(*error);
        }
        auto& descriptors = *m_Impl->descriptors;
        auto result = CreateRasterPipeline(m_Impl->resources.graphicsPipelines,
                                           descriptors.GetBackend(), operation, ShaderStage::Vertex,
                                           {desc.vertex, desc.fragment, desc.colorFormat,
                                            desc.cullMode, desc.depthFormat, desc.colorBlend});
        if (auto* error = std::get_if<RhiError>(&result))
        {
            return m_Impl->RememberFault(std::move(*error));
        }
        return OwnedGraphicsPipeline(m_Impl->resources, std::get<GraphicsPipelineHandle>(result));
    }

    std::variant<OwnedMeshPipeline, RhiError>
    Device::CreateMeshPipeline(const MeshPipelineDesc& desc)
    {
        constexpr auto operation = "create mesh pipeline";
        if (auto error = CheckBindless(operation))
        {
            return std::move(*error);
        }
        auto& descriptors = *m_Impl->descriptors;
        const auto limits = descriptors.GetInfo().meshShader;
        if (!limits)
        {
            return detail::UsageError(operation, "mesh shaders are not enabled");
        }
        if (!FitsGroup(desc.threadGroupSize, *limits))
        {
            const auto& [x, y, z] = desc.threadGroupSize;
            const auto& [a, b, c] = limits->localSize;
            return detail::UsageError(
                operation,
                std::format("invalid mesh group {}x{}x{} (maximum {}x{}x{}, {} invocations)", x, y,
                            z, a, b, c, limits->invocations)
                    .c_str());
        }
        if (!desc.maxOutputVertices || desc.maxOutputVertices > limits->outputVertices ||
            !desc.maxOutputPrimitives || desc.maxOutputPrimitives > limits->outputPrimitives)
        {
            return detail::UsageError(
                operation,
                std::format(
                    "invalid mesh output bounds: {} vertices, {} primitives (maximum {}, {})",
                    desc.maxOutputVertices, desc.maxOutputPrimitives, limits->outputVertices,
                    limits->outputPrimitives)
                    .c_str());
        }
        auto result = CreateRasterPipeline(m_Impl->resources.meshPipelines,
                                           descriptors.GetBackend(), operation, ShaderStage::Mesh,
                                           {desc.mesh, desc.fragment, desc.colorFormat,
                                            desc.cullMode, desc.depthFormat, desc.colorBlend});
        if (auto* error = std::get_if<RhiError>(&result))
        {
            return m_Impl->RememberFault(std::move(*error));
        }
        return OwnedMeshPipeline(m_Impl->resources, std::get<MeshPipelineHandle>(result));
    }

    std::variant<OwnedComputePipeline, RhiError>
    Device::CreateComputePipeline(const ComputePipelineDesc& desc)
    {
        constexpr auto operation = "create compute pipeline";
        if (auto error = CheckBindless(operation))
        {
            return std::move(*error);
        }
        auto& descriptors = *m_Impl->descriptors;
        auto& backend = descriptors.GetBackend();
        if (CheckShader(desc.compute, ShaderStage::Compute, descriptors.GetInfo()) ||
            !FitsGroup(desc.threadGroupSize, m_Impl->backend->GetComputeLimits()))
        {
            return detail::UsageError(operation,
                                      "incompatible compute shader, bindings or thread group size");
        }
        detail::PipelineSlot slot;
        slot.bindings = {desc.compute.passSizeBytes, desc.compute.pushSizeBytes};
        auto result = Publish(m_Impl->resources.computePipelines, std::move(slot),
                              backend.CreatePipeline(desc));
        if (auto* error = std::get_if<RhiError>(&result))
        {
            return m_Impl->RememberFault(std::move(*error));
        }
        return OwnedComputePipeline(m_Impl->resources, std::get<ComputePipelineHandle>(result));
    }

    void detail::DeviceResources::CollectPipelines()
    {
        if (const auto value = ReclaimThrough())
        {
            graphicsPipelines.Collect(*value);
            meshPipelines.Collect(*value);
            computePipelines.Collect(*value);
        }
    }

    void detail::DeviceResources::Release(GraphicsPipelineHandle handle) noexcept
    {
        owner.CheckThread();
        graphicsPipelines.Retire(handle, ReclaimThrough());
        --owner.liveChildren;
    }
    void detail::DeviceResources::Release(MeshPipelineHandle handle) noexcept
    {
        owner.CheckThread();
        meshPipelines.Retire(handle, ReclaimThrough());
        --owner.liveChildren;
    }
    void detail::DeviceResources::Release(ComputePipelineHandle handle) noexcept
    {
        owner.CheckThread();
        computePipelines.Retire(handle, ReclaimThrough());
        --owner.liveChildren;
    }

    template <typename Handle>
    OwnedPipeline<Handle>::OwnedPipeline(detail::DeviceResources& resources, Handle handle)
        : m_Resources(&resources), m_Handle(handle)
    {
        resources.AddBorrow();
    }

    template <typename Handle>
    OwnedPipeline<Handle>::OwnedPipeline(OwnedPipeline&& other) noexcept
        : m_Resources(std::exchange(other.m_Resources, nullptr)),
          m_Handle(std::exchange(other.m_Handle, {}))
    {
    }

    template <typename Handle>
    OwnedPipeline<Handle>& OwnedPipeline<Handle>::operator=(OwnedPipeline&& other) noexcept
    {
        if (this != &other)
        {
            Reset();
            m_Resources = std::exchange(other.m_Resources, nullptr);
            m_Handle = std::exchange(other.m_Handle, {});
        }
        return *this;
    }
    template <typename Handle> OwnedPipeline<Handle>::~OwnedPipeline()
    {
        Reset();
    }
    template <typename Handle> void OwnedPipeline<Handle>::Reset() noexcept
    {
        if (auto* resources = std::exchange(m_Resources, nullptr))
        {
            resources->Release(std::exchange(m_Handle, {}));
        }
    }
    template class OwnedPipeline<GraphicsPipelineHandle>;
    template class OwnedPipeline<MeshPipelineHandle>;
    template class OwnedPipeline<ComputePipelineHandle>;
}
