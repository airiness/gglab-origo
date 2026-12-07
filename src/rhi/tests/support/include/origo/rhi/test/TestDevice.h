#pragma once

#include <origo/rhi/Device.h>
#include <origo/rhi/Swapchain.h>

#include <vector>

namespace origo::rhi::test
{
    // Keeps the scripted backend alive while the public device and its children are in use.
    class TestDevice
    {
    public:
        explicit TestDevice(std::optional<BindlessDesc> bindless = {}, bool presentation = false);
        ~TestDevice();

        [[nodiscard]] Device& GetDevice();
        [[nodiscard]] Swapchain MakeSwapchain(Extent2D extent);
        void RejectNextSubmit();
        void RejectNextPresent();
        void SkipNextAcquire(AcquireStatus status);
        void InvalidateNextPresent();
        [[nodiscard]] std::vector<AdapterCandidate>
        QueryWindowAdapters(BindlessDesc limits, std::optional<BindlessDesc> request);
        [[nodiscard]] size_t GetPresentAttempts() const;
        void FailNextPipeline();
        [[nodiscard]] const std::vector<DrawArguments>& GetRecordedDraws() const;
        void FailNextEnd();
        void FailNextReset();
        void FailNextSubmit(RhiErrorKind fault);
        void FailNextWrite(RhiErrorKind fault);
        void Complete(SyncPoint point);
        [[nodiscard]] uint64_t GetLastSubmittedValue() const;
        [[nodiscard]] size_t GetSubmitAttempts() const;
        [[nodiscard]] size_t GetDispatchAttempts() const;
        [[nodiscard]] size_t GetBeginAttempts() const;
        [[nodiscard]] size_t GetWriteAttempts() const;
        [[nodiscard]] size_t GetWaitAttempts() const;
        [[nodiscard]] std::span<const std::byte> GetRecordedConstantBytes(size_t command) const;
        [[nodiscard]] std::vector<std::vector<uint32_t>> GetRecordedDescriptorIndices() const;
        [[nodiscard]] bool HasBackendViolations() const;

    private:
        struct Impl;
        std::unique_ptr<Impl> m_Impl;
    };
}
