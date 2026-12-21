#include "AllocationProbe.h"

#include <cstdlib>
#include <cstring>
#include <memory>
#include <new>

namespace
{
    thread_local bool failNext = false;
    thread_local bool probing = false;
    thread_local uint64_t allocations = 0;

    void* Check(void* pointer)
    {
        if (!pointer)
        {
            throw std::bad_alloc{};
        }
        if (probing)
        {
            ++allocations;
        }
        return pointer;
    }
}

namespace origo::profiling::test
{
    void FailAllocation() noexcept
    {
        failNext = true;
    }
    void StartProbe() noexcept
    {
        allocations = 0;
        probing = true;
    }

    uint64_t StopProbe() noexcept
    {
        probing = false;
        return allocations;
    }
}

void* operator new(size_t bytes)
{
    if (failNext)
    {
        failNext = false;
        throw std::bad_alloc{};
    }
    return Check(std::malloc(bytes ? bytes : 1));
}

void* operator new(size_t bytes, std::align_val_t alignment)
{
    // Use the same counted allocation for both paths. Keep the original pointer in the padding.
    const auto align = static_cast<size_t>(alignment);
    const size_t size = bytes ? bytes : 1;
    if (align > SIZE_MAX - sizeof(void*) || size > SIZE_MAX - sizeof(void*) - align)
    {
        throw std::bad_alloc{};
    }
    size_t space = size + align - 1;
    void* raw = ::operator new(sizeof(void*) + space);
    void* pointer = static_cast<char*>(raw) + sizeof(void*);
    std::align(align, size, pointer, space);
    std::memcpy(static_cast<char*>(pointer) - sizeof(void*), &raw, sizeof(raw));
    return pointer;
}

void* operator new[](size_t bytes)
{
    return ::operator new(bytes);
}

void* operator new[](size_t bytes, std::align_val_t alignment)
{
    return ::operator new(bytes, alignment);
}

void operator delete(void* pointer) noexcept
{
    std::free(pointer);
}

void operator delete(void* pointer, std::align_val_t) noexcept
{
    if (pointer)
    {
        void* raw;
        std::memcpy(&raw, static_cast<char*>(pointer) - sizeof(void*), sizeof(raw));
        ::operator delete(raw);
    }
}

void operator delete[](void* pointer) noexcept
{
    ::operator delete(pointer);
}

void operator delete(void* pointer, size_t) noexcept
{
    ::operator delete(pointer);
}

void operator delete[](void* pointer, size_t) noexcept
{
    ::operator delete(pointer);
}

void operator delete[](void* pointer, std::align_val_t alignment) noexcept
{
    ::operator delete(pointer, alignment);
}

void operator delete(void* pointer, size_t, std::align_val_t alignment) noexcept
{
    ::operator delete(pointer, alignment);
}

void operator delete[](void* pointer, size_t, std::align_val_t alignment) noexcept
{
    ::operator delete(pointer, alignment);
}
