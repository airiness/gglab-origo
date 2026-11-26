#pragma once

#include "BindlessAbiProbe.h"
#include "RhiImpl.h"

namespace origo::rhi
{
    struct DeviceAccess
    {
        static detail::DeviceBackend& Backend(Device& device) { return *device.m_Impl->backend; }
        static detail::BindlessBackend& Bindless(Device& device)
        {
            return *device.m_Impl->descriptors->m_Backend;
        }
        static detail::CommandStorage& Commands(Queue& queue) { return queue.m_Impl->Commands(); }
        static detail::BufferBackend& Buffer(Device& device, BufferHandle buffer)
        {
            return *device.m_Impl->resources.buffers.Find(buffer)->backend;
        }
        static RhiError LoseCompletion(Device& device)
        {
            return device.m_Impl->RememberFault({"bindless probe fault",
                                                 "completion unconfirmed",
                                                 {},
                                                 RhiErrorKind::ExecutionUnknown});
        }
    };
}

namespace origo::rhi::test
{
    struct GatedReadback
    {
        virtual ~GatedReadback() = default;
        virtual std::vector<std::byte> Finish(uint64_t value) = 0;
    };

    struct ComputeDispatch
    {
        virtual ~ComputeDispatch() = default;
        virtual void Dispatch(Queue& queue) = 0;
        virtual std::unique_ptr<GatedReadback> Block(Device& device, BufferHandle readback) = 0;
    };

    [[nodiscard]] BackendKind GetProbeBackend();
    [[nodiscard]] std::unique_ptr<ComputeDispatch> CreateCompute(Device& device,
                                                                 std::span<const uint32_t> shader);
}
