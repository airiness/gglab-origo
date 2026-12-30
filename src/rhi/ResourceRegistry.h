#pragma once

#include "Backend.h"

#include <origo/core/DevAssert.h>

#include <deque>
#include <limits>
#include <type_traits>
#include <vector>

namespace origo::rhi::detail
{
    enum class ResourceState
    {
        Vacant,
        Constructing,
        Live,
        Retiring,
        Exhausted
    };

    struct ResourceUse
    {
        uint64_t generation = 1;
        uint64_t lastSubmittedUse = 0;
        uint32_t next = 0;
        size_t descriptorPins = 0;
        ResourceState state = ResourceState::Vacant;
        bool pending = false;
        bool mapped = false;
        bool presentationPending = false;
    };

    struct TextureSlot : ResourceUse
    {
        TextureDesc desc;
        std::unique_ptr<TextureBackend> backend;
        // Declared by a barrier or a successful use and cleared when the batch is settled.
        std::optional<ImageLayout> pendingLayout;
        std::vector<std::optional<ImageLayout>> otherPendingLayouts;

        [[nodiscard]] const std::optional<ImageLayout>&
        PendingLayout(TextureSubresource subresource) const
        {
            const auto index = SubresourceIndex(desc.mipCount, subresource);
            return index ? otherPendingLayouts[index - 1] : pendingLayout;
        }

        [[nodiscard]] std::optional<ImageLayout>& PendingLayout(TextureSubresource subresource)
        {
            const auto index = SubresourceIndex(desc.mipCount, subresource);
            return index ? otherPendingLayouts[index - 1] : pendingLayout;
        }
        bool swapchainImage = false;
    };

    struct TextureUse
    {
        TextureSlot* texture;
        TextureSubresource subresource;
    };

    struct PipelineSlot : ResourceUse
    {
        std::unique_ptr<PipelineBackend> backend;
        BindingRequirements bindings;
    };

    struct GraphicsPipelineSlot : PipelineSlot
    {
        TextureFormat colorFormat{};
        std::optional<TextureFormat> depthFormat;
        ColorBlendMode colorBlend = ColorBlendMode::Opaque;
    };

    struct BufferSlot : ResourceUse
    {
        struct Copy
        {
            std::optional<TextureReadbackInfo> textureCopy;
            uint64_t offsetBytes;
            size_t sizeBytes;
            uint64_t serial;
            uint64_t completion = 0;
            bool hostReadBarrier = false;
        };

        uint64_t SetReadback(uint64_t offsetBytes, size_t sizeBytes,
                             std::optional<TextureReadbackInfo> textureCopy = {})
        {
            const auto serial = ++copySerial;
            latestCopy = Copy{std::move(textureCopy), offsetBytes, sizeBytes, serial};
            return serial;
        }

        BufferDesc desc;
        uint64_t copySerial = 0;
        std::unique_ptr<BufferBackend> backend;
        std::optional<Copy> latestCopy;
    };

    template <typename Handle, typename Slot> class ResourceRegistry
    {
    public:
        explicit ResourceRegistry(uint64_t deviceId) : m_DeviceId(deviceId) {}

        [[nodiscard]] uint32_t Reserve()
        {
            uint32_t index = m_Free;
            if (index)
            {
                m_Free = At(index).next;
            }
            else
            {
                if (m_Slots.size() == std::numeric_limits<uint32_t>::max())
                {
                    return 0;
                }
                m_Slots.emplace_back();
                index = static_cast<uint32_t>(m_Slots.size());
            }
            At(index).state = ResourceState::Constructing;
            return index;
        }

        void Discard(uint32_t index)
        {
            ORIGO_DEV_ASSERT(At(index).state == ResourceState::Constructing);
            Recycle(index, At(index).generation);
        }

        [[nodiscard]] Handle Publish(uint32_t index, Slot slot)
        {
            auto& target = At(index);
            ORIGO_DEV_ASSERT(target.state == ResourceState::Constructing);
            slot.generation = target.generation;
            slot.state = ResourceState::Live;
            target = std::move(slot);
            return Handle(m_DeviceId, index, target.generation);
        }

        [[nodiscard]] Slot* Find(Handle handle)
        {
            auto* slot = Resolve(handle);
            return slot && slot->state == ResourceState::Live ? slot : nullptr;
        }

        // A recorded use or an active CPU mapping protects the same slot through retirement.
        [[nodiscard]] Slot& BorrowedSlot(Handle handle)
        {
            auto* slot = Resolve(handle);
            ORIGO_DEV_ASSERT(slot && (slot->state == ResourceState::Live ||
                                      slot->state == ResourceState::Retiring));
            return *slot;
        }

        void Retire(Handle handle, std::optional<uint64_t> completed = {})
        {
            Retire(handle, completed, [](Slot&) {});
        }

        template <typename Release>
        void Retire(Handle handle, std::optional<uint64_t> completed, Release release)
        {
            auto& slot = BorrowedSlot(handle);
            if (slot.state == ResourceState::Live)
            {
                slot.state = ResourceState::Retiring;
                if (completed && CanReclaim(slot, *completed))
                {
                    release(slot);
                    Reclaim(handle.m_Index);
                    return;
                }
                slot.next = m_Retiring;
                m_Retiring = handle.m_Index;
            }
        }

        void Collect(uint64_t completed)
        {
            Collect(completed, [](Slot&) {});
        }

        template <typename Release> void Collect(uint64_t completed, Release release)
        {
            auto* link = &m_Retiring;
            while (*link)
            {
                const auto index = *link;
                auto& slot = At(index);
                if (!CanReclaim(slot, completed))
                {
                    link = &slot.next;
                    continue;
                }
                *link = slot.next;
                release(slot);
                Reclaim(index);
            }
        }

        template <typename Visit> void VisitSlots(Visit visit)
        {
            for (auto& slot : m_Slots)
            {
                visit(slot);
            }
        }

        template <typename Visit> void VisitSlots(Visit visit) const
        {
            for (const auto& slot : m_Slots)
            {
                visit(slot);
            }
        }

    private:
        friend struct ResourceRegistryAccess;

        [[nodiscard]] static bool CanReclaim(const Slot& slot, uint64_t completed)
        {
            return !slot.pending && !slot.mapped && !slot.presentationPending &&
                   !slot.descriptorPins && slot.lastSubmittedUse <= completed;
        }

        [[nodiscard]] Slot& At(uint32_t index) { return m_Slots[index - 1]; }

        [[nodiscard]] Slot* Resolve(Handle handle)
        {
            if (handle.m_DeviceId != m_DeviceId || !handle.m_Index ||
                handle.m_Index > m_Slots.size())
            {
                return nullptr;
            }
            auto& slot = At(handle.m_Index);
            return handle.m_Generation == slot.generation ? &slot : nullptr;
        }

        static void Clear(Slot& slot)
        {
            if constexpr (std::is_same_v<Slot, TextureSlot>)
            {
                // Swapchain images have no owned metadata. Drop the borrow in place:
                // even an empty replacement string can allocate during lost-device
                // teardown. Publish overwrites the description before the next use.
                if (slot.swapchainImage)
                {
                    slot.backend.reset();
                    static_cast<ResourceUse&>(slot) = {};
                    slot.pendingLayout.reset();
                    slot.swapchainImage = false;
                    return;
                }
            }
            slot = {};
        }

        void Recycle(uint32_t index, uint64_t generation)
        {
            auto& slot = At(index);
            Clear(slot);
            slot.generation = generation;
            slot.next = m_Free;
            m_Free = index;
        }

        void Reclaim(uint32_t index)
        {
            auto& slot = At(index);
            if (slot.generation == std::numeric_limits<uint64_t>::max())
            {
                Clear(slot);
                slot.state = ResourceState::Exhausted;
            }
            else
            {
                Recycle(index, slot.generation + 1);
            }
        }

        uint64_t m_DeviceId;
        // Pending batches hold pointers to published slots. Neither growth nor retirement moves
        // them, and the pending flag prevents their identity from changing during settlement.
        std::deque<Slot> m_Slots;
        uint32_t m_Free = 0;
        uint32_t m_Retiring = 0;
    };

    struct DeviceResources
    {
        DeviceResources(Device::Impl& owner, uint64_t id)
            : owner(owner), textures(id), buffers(id), graphicsPipelines(id), meshPipelines(id),
              computePipelines(id)
        {
        }

        void AddBorrow();
        void Release(TextureHandle handle) noexcept;
        void Release(BufferHandle handle) noexcept;
        void Release(GraphicsPipelineHandle handle) noexcept;
        void Release(MeshPipelineHandle handle) noexcept;
        void Release(ComputePipelineHandle handle) noexcept;
        void CollectPipelines();
        void Unmap(BufferHandle handle) noexcept;
        void Collect();

        Device::Impl& owner;
        ResourceRegistry<TextureHandle, TextureSlot> textures;
        ResourceRegistry<BufferHandle, BufferSlot> buffers;
        ResourceRegistry<GraphicsPipelineHandle, GraphicsPipelineSlot> graphicsPipelines;
        ResourceRegistry<MeshPipelineHandle, GraphicsPipelineSlot> meshPipelines;
        ResourceRegistry<ComputePipelineHandle, PipelineSlot> computePipelines;
        uint64_t completed = 0;
        bool lost = false;
        bool retained = false;

    private:
        friend class DeviceDescriptors;

        [[nodiscard]] std::optional<uint64_t> ReclaimThrough() const;
        void CollectResources(uint64_t value);
    };
}
