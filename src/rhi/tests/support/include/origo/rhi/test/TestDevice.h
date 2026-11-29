#pragma once

#include <origo/rhi/Device.h>

namespace origo::rhi::test
{
    // Keeps the scripted backend alive while the public device and its children are in use.
    class TestDevice
    {
    public:
        TestDevice();
        ~TestDevice();

        [[nodiscard]] Device& GetDevice();
        void RejectNextSubmit();
        void FailNextEnd();
        void FailNextSubmit(RhiErrorKind fault);
        void Complete(SyncPoint point);
        [[nodiscard]] uint64_t GetLastSubmittedValue() const;
        [[nodiscard]] size_t GetSubmitAttempts() const;
        [[nodiscard]] bool HasBackendViolations() const;

    private:
        struct Impl;
        std::unique_ptr<Impl> m_Impl;
    };
}
