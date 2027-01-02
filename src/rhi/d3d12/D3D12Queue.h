#pragma once

#include "Backend.h"
#include "D3D12Native.h"

namespace origo::rhi::d3d12
{
    struct Device;

    struct GraphicsQueue final : detail::QueueBackend
    {
        explicit GraphicsQueue(Device& owner) : owner(owner) {}
        ~GraphicsQueue() override;

        uint64_t MaxSignalValue() const override { return UINT64_MAX - 1; }
        std::variant<std::unique_ptr<detail::CommandStorage>, RhiError> CreateStorage() override;
        std::variant<uint64_t, RhiError> Query() override;
        std::variant<TimestampCapabilities, RhiError> TimestampClock() override;
        detail::TimestampPageResult CreateTimestampPage(uint32_t capacity) override;
        std::variant<CompletionStatus, RhiError> Wait(uint64_t value, uint64_t timeoutNs,
                                                      const char* context,
                                                      RhiErrorKind& failureKind) override;
        RhiError DescribeTimeout(const char* context) const override;
        void Submit(detail::CommandStorage& storage, uint64_t value,
                    const detail::SubmissionSync* sync, const char* context,
                    detail::NativeSubmission& submission) override;

        Device& owner;
        ComPtr<ID3D12CommandQueue> queue;
        ComPtr<ID3D12Fence> fence;
        HANDLE event = nullptr;
    };
}
