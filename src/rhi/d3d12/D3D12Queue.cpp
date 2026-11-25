#include "D3D12Queue.h"

#include "D3D12CommandList.h"
#include "D3D12Device.h"
#include "D3D12Fence.h"
#include "D3D12Results.h"

namespace origo::rhi::d3d12
{
    GraphicsQueue::~GraphicsQueue()
    {
        if (owner.retainNative)
        {
            static_cast<void>(queue.Detach());
            static_cast<void>(fence.Detach());
            return;
        }
        // A timed-out registration may still refer to this event until the fence is released.
        queue.Reset();
        fence.Reset();
        if (event)
        {
            CloseHandle(event);
        }
    }

    std::variant<uint64_t, RhiError> GraphicsQueue::Query()
    {
        return QueryFence(owner, *fence.Get());
    }

    std::variant<CompletionStatus, RhiError> GraphicsQueue::Wait(uint64_t value, uint64_t timeoutNs,
                                                                 const char* context)
    {
        return WaitForFence(owner, *fence.Get(), event, value, timeoutNs, context);
    }

    RhiError GraphicsQueue::DescribeTimeout(const char* context) const
    {
        return {"ID3D12Fence::SetEventOnCompletion", context, Code(kCompletionTimeout)};
    }

    std::variant<std::monostate, detail::NativeNotEnqueued, RhiError>
    GraphicsQueue::Submit(detail::CommandStorage& storage, uint64_t value,
                          const detail::SubmissionSync* sync, const char* context)
    {
        if (sync)
        {
            return detail::NativeNotEnqueued{
                detail::UsageError("submit", "D3D12 does not use external submission sync")};
        }
        auto& commands = static_cast<GraphicsCommands&>(storage);
        ID3D12CommandList* lists[] = {commands.list.Get()};
        queue->ExecuteCommandLists(1, lists);
        const auto result = queue->Signal(fence.Get(), value);
        if (FAILED(result))
        {
            return owner.Error("ID3D12CommandQueue::Signal", context, result, true);
        }
        return std::monostate{};
    }
}
