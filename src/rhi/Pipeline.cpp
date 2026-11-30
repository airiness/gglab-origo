#include "RhiImpl.h"

#include <algorithm>

namespace origo::rhi
{
    namespace
    {
        bool IsShader(const PipelineShader& shader, ShaderStage stage, BindlessInfo info)
        {
            const auto profile = info.strategy == BindlessStrategy::VulkanMutableV1
                                     ? ShaderProfile::VulkanSpirv16
                                     : ShaderProfile::D3d12Sm66;
            return shader.stage == stage && shader.profile == profile &&
                   shader.binding == info.strategy && !shader.entryPoint.empty() &&
                   shader.entryPoint.find('\0') == std::string_view::npos &&
                   !shader.bytecode.empty() &&
                   (profile != ShaderProfile::VulkanSpirv16 ||
                    shader.bytecode.size() % sizeof(uint32_t) == 0) &&
                   shader.passSizeBytes % 16 == 0 &&
                   shader.passSizeBytes <= shader::bindless::kMaxPassConstantBytes &&
                   shader.passSizeBytes <= info.maxConstantRangeBytes &&
                   shader.pushSizeBytes % sizeof(uint32_t) == 0 &&
                   shader.pushSizeBytes <= shader::bindless::kPushDataSizeBytes;
        }

        bool Compatible(uint32_t a, uint32_t b)
        {
            return !a || !b || a == b;
        }

        bool FitsGroup(std::array<uint32_t, 3> group, const detail::ComputeLimits& limits)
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
        const auto info = descriptors.GetInfo();
        if (!IsShader(desc.vertex, ShaderStage::Vertex, info) ||
            !IsShader(desc.fragment, ShaderStage::Fragment, info) ||
            !Compatible(desc.vertex.passSizeBytes, desc.fragment.passSizeBytes) ||
            !Compatible(desc.vertex.pushSizeBytes, desc.fragment.pushSizeBytes) ||
            (desc.cullMode != CullMode::None && desc.cullMode != CullMode::Back) ||
            (desc.depthFormat && *desc.depthFormat != TextureFormat::D32Float) ||
            (desc.colorBlend != ColorBlendMode::Opaque &&
             desc.colorBlend != ColorBlendMode::Alpha) ||
            (desc.colorFormat != TextureFormat::Rgba8Unorm &&
             desc.colorFormat != TextureFormat::Rgba8Srgb &&
             desc.colorFormat != TextureFormat::Bgra8Unorm &&
             desc.colorFormat != TextureFormat::Bgra8Srgb))
        {
            return detail::UsageError(operation,
                                      "incompatible shader stages, bindings or attachment state");
        }
        detail::GraphicsPipelineSlot slot;
        slot.colorFormat = desc.colorFormat;
        slot.depthFormat = desc.depthFormat;
        slot.colorBlend = desc.colorBlend;
        slot.bindings = {std::max(desc.vertex.passSizeBytes, desc.fragment.passSizeBytes),
                         std::max(desc.vertex.pushSizeBytes, desc.fragment.pushSizeBytes)};
        auto result = Publish(m_Impl->resources.graphicsPipelines, std::move(slot),
                              descriptors.GetBackend().CreatePipeline(desc));
        if (auto* error = std::get_if<RhiError>(&result))
        {
            return m_Impl->RememberFault(std::move(*error));
        }
        return OwnedGraphicsPipeline(m_Impl->resources, std::get<GraphicsPipelineHandle>(result));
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
        if (!IsShader(desc.compute, ShaderStage::Compute, descriptors.GetInfo()) ||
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
            computePipelines.Collect(*value);
        }
    }

    void detail::DeviceResources::Release(GraphicsPipelineHandle handle) noexcept
    {
        owner.CheckThread();
        graphicsPipelines.Retire(handle, ReclaimThrough());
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
    template class OwnedPipeline<ComputePipelineHandle>;
}
