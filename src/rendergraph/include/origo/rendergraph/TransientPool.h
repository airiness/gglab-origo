#pragma once

#include <origo/rendergraph/Synchronization.h>
#include <origo/rhi/Queue.h>

#include <memory>
#include <string>

namespace origo::rhi
{
    class Device;
}

namespace origo::rendergraph
{
    // The host owns one pool for its device and destroys it before shutting that device down.
    // The pool must outlive every unsettled graph batch that borrowed from it.
    class TransientPool
    {
    public:
        explicit TransientPool(rhi::Device& device);
        ~TransientPool();
        TransientPool(const TransientPool&) = delete;
        TransientPool& operator=(const TransientPool&) = delete;

        // Reclaims idle and completed entries without waiting or releasing leased storage.
        [[nodiscard]] std::variant<size_t, rhi::RhiError> Trim();

    private:
        friend class detail::Recorder;
        friend class ExecutionBatch;
        struct Entry
        {
            uint64_t id;
            std::variant<rhi::TextureDesc, rhi::BufferDesc> spec;
            std::variant<rhi::OwnedTexture, rhi::OwnedBuffer> physical;
            std::vector<FinalAccess> access;
            std::optional<rhi::SyncPoint> lastUse;
            bool leased = false;
        };
        [[nodiscard]] std::variant<Entry*, rhi::RhiError> Acquire(const PlannedResource& resource);
        [[nodiscard]] std::variant<bool, rhi::RhiError> IsIdle(Entry& entry);

        rhi::Device* m_Device;
        std::vector<std::unique_ptr<Entry>> m_Entries;
        uint64_t m_NextId = 1;
        bool m_Faulted = false;
    };

    struct TransientAllocation
    {
        ResourceIndex resource;
        uint64_t allocation;
        std::string name;
        // Effective creation spec, including any usage added for capture.
        std::variant<rhi::TextureDesc, rhi::BufferDesc> spec;
    };
}
