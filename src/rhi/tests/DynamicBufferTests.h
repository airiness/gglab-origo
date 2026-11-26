#pragma once

#include <origo/rhi/Device.h>

#include <functional>

namespace origo::rhi::tests
{
    struct DynamicBufferTestHooks
    {
        std::function<void()> block;
        std::function<void()> release;
        std::function<void(size_t, BufferHandle)> inspect;
    };

    void CheckDynamicBufferSlots(Device& device, const DynamicBufferTestHooks& hooks);
}
