#pragma once

#include "RhiImpl.h"

namespace origo::rhi::detail
{
    struct RhiTestAccess
    {
        [[nodiscard]] static DeviceBackend& GetDeviceBackend(Device& device)
        {
            return *device.m_Impl->backend;
        }

        [[nodiscard]] static const BufferBackend& GetBufferBackend(const Device& device,
                                                                   BufferHandle buffer)
        {
            return *device.m_Impl->resources.buffers.Find(buffer)->backend;
        }

        [[nodiscard]] static const BindlessBackend& GetBindlessBackend(const Device& device)
        {
            return *device.m_Impl->descriptors->m_Backend;
        }

        [[nodiscard]] static const CommandStorage& GetCommands(const Queue& queue)
        {
            return queue.m_Impl->Commands();
        }

        // Exercise native finalization errors while keeping the texture tracked by the batch.
        static void RecordUncheckedTextureBarrier(Device& device, TextureHandle handle,
                                                  const TextureTransition& transition)
        {
            auto& owner = *device.m_Impl;
            auto& queue = *owner.graphics.m_Impl;
            auto& texture = *owner.resources.textures.Find(handle);
            queue.UseResource(texture);
            queue.RecordTextureBarrier(texture, transition);
        }

        [[nodiscard]] static RhiError MarkCompletionUnknown(Device& device)
        {
            return device.m_Impl->RememberFault({"bindless probe fault",
                                                 "completion unconfirmed",
                                                 {},
                                                 RhiErrorKind::ExecutionUnknown});
        }
    };
}
