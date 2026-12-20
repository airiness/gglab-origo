#include "D3D12CommandList.h"
#include "D3D12Device.h"

#include <cstring>

namespace origo::rhi::d3d12
{
    namespace
    {
        struct TimestampHeap final : detail::TimestampBackend
        {
            explicit TimestampHeap(Device& owner) : owner(owner) {}
            ~TimestampHeap() override
            {
                if (owner.retainNative)
                {
                    static_cast<void>(heap.Detach());
                    static_cast<void>(readback.Detach());
                }
            }

            std::optional<RhiError> Reset(detail::CommandStorage&, uint32_t) override { return {}; }

            std::optional<RhiError> Write(detail::CommandStorage& storage, uint32_t index) override
            {
                static_cast<GraphicsCommands&>(storage).list->EndQuery(
                    heap.Get(), D3D12_QUERY_TYPE_TIMESTAMP, index);
                return {};
            }

            std::optional<RhiError> Resolve(detail::CommandStorage& storage,
                                            uint32_t count) override
            {
                static_cast<GraphicsCommands&>(storage).list->ResolveQueryData(
                    heap.Get(), D3D12_QUERY_TYPE_TIMESTAMP, 0, count, readback.Get(), 0);
                return {};
            }

            std::optional<RhiError> Read(std::span<uint64_t> ticks,
                                         RhiErrorKind& failureKind) override
            {
                const D3D12_RANGE range{0, ticks.size_bytes()};
                void* bytes = nullptr;
                const auto result = readback->Map(0, &range, &bytes);
                if (FAILED(result))
                {
                    return owner.ReadError("ID3D12Resource::Map", "timestamps", result,
                                           failureKind);
                }
                std::memcpy(ticks.data(), bytes, ticks.size_bytes());
                const D3D12_RANGE noWrites{};
                readback->Unmap(0, &noWrites);
                return {};
            }

            Device& owner;
            ComPtr<ID3D12QueryHeap> heap;
            ComPtr<ID3D12Resource> readback;
        };
    }

    std::variant<TimestampCapabilities, RhiError> GraphicsQueue::TimestampClock()
    {
        uint64_t frequency = 0;
        const auto result = queue->GetTimestampFrequency(&frequency);
        if (FAILED(result))
        {
            return owner.Error("ID3D12CommandQueue::GetTimestampFrequency", "graphics queue",
                               result);
        }
        return TimestampCapabilities{TimestampStage::EndOfPipe, 64, 0, frequency};
    }

    detail::TimestampPageResult GraphicsQueue::CreateTimestampPage(uint32_t capacity)
    {
        auto page = std::make_unique<TimestampHeap>(owner);
        const D3D12_QUERY_HEAP_DESC queries{D3D12_QUERY_HEAP_TYPE_TIMESTAMP, capacity, 0};
        auto result = owner.device->CreateQueryHeap(&queries, IID_PPV_ARGS(&page->heap));
        if (FAILED(result))
        {
            return owner.Error("ID3D12Device::CreateQueryHeap", "timestamps", result);
        }
        // Each page owns an independent, eight-byte-aligned resolve destination.
        const D3D12_HEAP_PROPERTIES props{.Type = D3D12_HEAP_TYPE_READBACK};
        const D3D12_RESOURCE_DESC buffer{.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER,
                                         .Width = uint64_t{capacity} * sizeof(uint64_t),
                                         .Height = 1,
                                         .DepthOrArraySize = 1,
                                         .MipLevels = 1,
                                         .SampleDesc = {1, 0},
                                         .Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR};
        result = owner.device->CreateCommittedResource(&props, D3D12_HEAP_FLAG_NONE, &buffer,
                                                       D3D12_RESOURCE_STATE_COPY_DEST, nullptr,
                                                       IID_PPV_ARGS(&page->readback));
        if (FAILED(result))
        {
            return owner.Error("ID3D12Device::CreateCommittedResource", "timestamp readback",
                               result);
        }
        return page;
    }
}
