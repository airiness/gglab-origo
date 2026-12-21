#include <origo/core/DevAssert.h>
#include <origo/rhi/test/AllocationCounter.h>
#include <origo/rhi/test/TestDevice.h>

#include <cstdlib>
#include <malloc.h>
#include <new>

namespace origo::rhi::test
{
    namespace
    {
        thread_local AllocationCounter* activeCounter = nullptr;
        thread_local bool failNext = false;
        thread_local bool failAll = false;
        thread_local size_t minimumFailureBytes = 0;
    }

    AllocationCounter::AllocationCounter(const TestDevice& device, uint64_t submissionValue,
                                         AllocationCounts& counts) noexcept
        : m_Device(device), m_SubmissionValue(submissionValue),
          m_PresentAttempts(device.GetPresentAttempts()), m_Counts(counts)
    {
        ORIGO_DEV_ASSERT(!activeCounter);
        activeCounter = this;
    }

    AllocationCounter::~AllocationCounter()
    {
        activeCounter = nullptr;
    }

    void AllocationCounter::FailUntilCleared() noexcept
    {
        failAll = true;
    }

    bool AllocationCounter::ClearPendingFailure() noexcept
    {
        const bool pending = failNext || failAll;
        failAll = false;
        failNext = false;
        return pending;
    }

    void AllocationCounter::FailNextAllocation(size_t minimumBytes) noexcept
    {
        minimumFailureBytes = minimumBytes;
        failNext = true;
    }

    void AllocationCounter::Record(size_t bytes)
    {
        if (failAll || (failNext && bytes >= minimumFailureBytes))
        {
            failNext = false;
            throw std::bad_alloc{};
        }
        if (auto* counter = activeCounter)
        {
            if (bytes && counter->m_Remaining && counter->m_FailSize == bytes)
            {
                --counter->m_Remaining;
                throw std::bad_alloc{};
            }
            auto& counts = counter->m_Counts;
            if (counter->m_Device.GetPresentAttempts() > counter->m_PresentAttempts)
            {
                ++counts.afterPresentEntry;
            }
            else if (counter->m_Device.GetLastSubmittedValue() >= counter->m_SubmissionValue)
            {
                ++counts.afterEnqueue;
            }
            else
            {
                ++counts.beforeEnqueue;
            }
        }
    }
}

void* operator new(size_t bytes)
{
    origo::rhi::test::AllocationCounter::Record(bytes);
    if (auto* result = std::malloc(bytes ? bytes : 1))
    {
        return result;
    }
    throw std::bad_alloc{};
}

void* operator new[](size_t bytes)
{
    return ::operator new(bytes);
}

void operator delete(void* pointer) noexcept
{
    std::free(pointer);
}

void operator delete[](void* pointer) noexcept
{
    std::free(pointer);
}

void operator delete(void* pointer, size_t) noexcept
{
    std::free(pointer);
}

void operator delete[](void* pointer, size_t) noexcept
{
    std::free(pointer);
}

void* operator new(size_t bytes, std::align_val_t alignment)
{
    origo::rhi::test::AllocationCounter::Record(bytes);
    if (auto* result = _aligned_malloc(bytes ? bytes : 1, static_cast<size_t>(alignment)))
    {
        return result;
    }
    throw std::bad_alloc{};
}

void* operator new[](size_t bytes, std::align_val_t alignment)
{
    return ::operator new(bytes, alignment);
}

void operator delete(void* pointer, std::align_val_t) noexcept
{
    _aligned_free(pointer);
}

void operator delete[](void* pointer, std::align_val_t) noexcept
{
    _aligned_free(pointer);
}

void operator delete(void* pointer, size_t, std::align_val_t) noexcept
{
    _aligned_free(pointer);
}

void operator delete[](void* pointer, size_t, std::align_val_t) noexcept
{
    _aligned_free(pointer);
}
