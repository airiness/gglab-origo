#pragma once

#include <origo/rhi/Device.h>
#include <origo/rhi/Swapchain.h>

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
        [[nodiscard]] size_t GetPresentAttempts() const;
        void FailNextEnd();
        void FailNextSubmit(RhiErrorKind fault);
        void FailNextWrite(RhiErrorKind fault);
        void Complete(SyncPoint point);
        [[nodiscard]] uint64_t GetLastSubmittedValue() const;
        [[nodiscard]] size_t GetSubmitAttempts() const;
        [[nodiscard]] bool HasBackendViolations() const;

    private:
        struct Impl;
        std::unique_ptr<Impl> m_Impl;
    };
}
