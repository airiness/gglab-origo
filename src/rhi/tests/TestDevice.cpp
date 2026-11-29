#include <origo/rhi/test/TestDevice.h>

#include "ContractTestSupport.h"

namespace origo::rhi::test
{
    struct TestDevice::Impl
    {
        fake::Gpu gpu;
        Instance instance = fake::CreateInstance(gpu);
        Device device = tests::CreateDevice(instance);
    };

    TestDevice::TestDevice() : m_Impl(std::make_unique<Impl>())
    {
    }
    TestDevice::~TestDevice() = default;

    Device& TestDevice::GetDevice()
    {
        return m_Impl->device;
    }

    void TestDevice::RejectNextSubmit()
    {
        auto& gpu = m_Impl->gpu;
        gpu.Plan(fake::Operation::Submit, gpu.CountCalls(fake::Operation::Submit) + 1,
                 detail::NativeNotEnqueued{RhiError{"fake submit", "not enqueued"}});
    }

    void TestDevice::FailNextEnd()
    {
        auto& gpu = m_Impl->gpu;
        gpu.Plan(fake::Operation::End, gpu.CountCalls(fake::Operation::End) + 1,
                 RhiError{"fake end", "recording could not be finalized"});
    }

    void TestDevice::FailNextSubmit(RhiErrorKind fault)
    {
        auto& gpu = m_Impl->gpu;
        gpu.Plan(fake::Operation::Submit, gpu.CountCalls(fake::Operation::Submit) + 1,
                 RhiError{"fake submit", "terminal submission fault", {}, fault});
    }

    void TestDevice::Complete(SyncPoint point)
    {
        m_Impl->gpu.Complete(point.GetValue());
    }
    uint64_t TestDevice::GetLastSubmittedValue() const
    {
        return m_Impl->gpu.submitted;
    }
    size_t TestDevice::GetSubmitAttempts() const
    {
        return m_Impl->gpu.CountCalls(fake::Operation::Submit);
    }
    bool TestDevice::HasBackendViolations() const
    {
        return !m_Impl->gpu.violations.empty();
    }
}
