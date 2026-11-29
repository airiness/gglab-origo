#pragma once

#include "RhiImpl.h"

namespace origo::rhi::detail
{
    struct RhiTestAccess
    {
        struct RecordingState
        {
            const CommandStorage* commands;
            const TextureSlot* colorAttachment;
            const TextureSlot* depthAttachment;
            const ResourceUse* swapchainTarget;
            uint64_t reservation;
            Queue::Impl::Recording recording;
            std::vector<std::pair<const ResourceUse*, bool>> references;
            std::vector<std::pair<const TextureSlot*, std::optional<ImageLayout>>> layouts;
            std::vector<std::pair<const BufferSlot*, uint64_t>> readbacks;

            bool operator==(const RecordingState&) const = default;
        };

        [[nodiscard]] static RecordingState GetRecordingState(const Queue& queue)
        {
            const auto& impl = *queue.m_Impl;
            const auto& batch = *impl.m_Batch;
            RecordingState state{&impl.Commands(),      batch.colorAttachment,
                                 batch.depthAttachment, batch.swapchainTarget,
                                 batch.reservedValue,   batch.recording};
            for (const auto* resource : batch.resourceUses.m_Uses)
            {
                state.references.emplace_back(resource, resource->pending);
            }
            for (const auto& use : batch.resourceUses.m_TransitionedTextures)
            {
                state.layouts.emplace_back(use.texture,
                                           use.texture->PendingLayout(use.subresource));
            }
            for (const auto* buffer : batch.resourceUses.m_Readbacks)
            {
                state.readbacks.emplace_back(buffer, buffer->copySerial);
            }
            return state;
        }

        [[nodiscard]] static const TextureSlot& GetTextureSlot(const Device& device,
                                                               TextureHandle texture)
        {
            return *device.m_Impl->resources.textures.Find(texture);
        }

        struct TextureRegistryState
        {
            size_t slots = 0;
            size_t occupied = 0;
            size_t liveChildren = 0;
            bool operator==(const TextureRegistryState&) const = default;
        };

        [[nodiscard]] static TextureRegistryState GetTextureRegistryState(const Device& device)
        {
            TextureRegistryState state{.liveChildren = device.m_Impl->liveChildren};
            device.m_Impl->resources.textures.VisitSlots(
                [&](const auto& slot)
                {
                    ++state.slots;
                    state.occupied += slot.state != ResourceState::Vacant &&
                                      slot.state != ResourceState::Exhausted;
                });
            return state;
        }

        template <typename Handle> static auto& PipelineRegistry(Queue& queue)
        {
            auto& resources = queue.m_Impl->owner.resources;
            if constexpr (std::is_same_v<Handle, GraphicsPipelineHandle>)
            {
                return resources.graphicsPipelines;
            }
            else
            {
                return resources.computePipelines;
            }
        }

        template <typename Handle> static bool BindPipeline(Queue& queue, Handle handle)
        {
            auto* slot = PipelineRegistry<Handle>(queue).Find(handle);
            if (!slot)
            {
                return false;
            }
            queue.m_Impl->UseResource(*slot);
            slot->backend->Bind(queue.m_Impl->Commands());
            return true;
        }

        template <typename Handle> static size_t PipelineCount(Queue& queue)
        {
            size_t count = 0;
            PipelineRegistry<Handle>(queue).VisitSlots([&](const auto& slot)
                                                       { count += slot.backend != nullptr; });
            return count;
        }

        [[nodiscard]] static DeviceBackend& GetDeviceBackend(Device& device)
        {
            return *device.m_Impl->backend;
        }

        [[nodiscard]] static const BufferBackend& GetBufferBackend(const Device& device,
                                                                   BufferHandle buffer)
        {
            return *GetBufferSlot(device, buffer).backend;
        }

        [[nodiscard]] static const BufferSlot& GetBufferSlot(const Device& device,
                                                             BufferHandle buffer)
        {
            return *device.m_Impl->resources.buffers.Find(buffer);
        }

        [[nodiscard]] static const DescriptorSlot* FindResourceDescriptor(const Device& device,
                                                                          uint32_t index)
        {
            const DescriptorSlot* result = nullptr;
            device.m_Impl->descriptors->m_Registry.VisitSlots(
                [&](const DescriptorSlot& slot)
                {
                    if (slot.state == ResourceState::Live && slot.kind != DescriptorKind::Sampler &&
                        slot.physicalIndex == index)
                    {
                        result = &slot;
                    }
                });
            return result;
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
