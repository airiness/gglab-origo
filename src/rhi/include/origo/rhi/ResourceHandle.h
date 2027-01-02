#pragma once

#include <cstdint>

namespace origo::rhi
{
    namespace detail
    {
        struct BufferTag;
        struct TextureTag;
        struct GraphicsPipelineTag;
        struct MeshPipelineTag;
        struct ComputePipelineTag;
        template <typename Handle, typename Slot> class ResourceRegistry;
    }

    template <typename Tag> class ResourceHandle
    {
    public:
        ResourceHandle() = default;
        bool operator==(const ResourceHandle&) const = default;

    private:
        template <typename Handle, typename Slot> friend class detail::ResourceRegistry;

        ResourceHandle(uint64_t deviceId, uint32_t index, uint64_t generation)
            : m_DeviceId(deviceId), m_Index(index), m_Generation(generation)
        {
        }

        uint64_t m_DeviceId = 0;
        uint32_t m_Index = 0;
        uint64_t m_Generation = 0;
    };

    using BufferHandle = ResourceHandle<detail::BufferTag>;
    using TextureHandle = ResourceHandle<detail::TextureTag>;
    using GraphicsPipelineHandle = ResourceHandle<detail::GraphicsPipelineTag>;
    using MeshPipelineHandle = ResourceHandle<detail::MeshPipelineTag>;
    using ComputePipelineHandle = ResourceHandle<detail::ComputePipelineTag>;
}
