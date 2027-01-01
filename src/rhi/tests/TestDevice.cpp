#include <origo/core/Require.h>
#include <origo/rhi/test/TestDevice.h>

#include "ContractTestSupport.h"

namespace origo::rhi::test
{
    struct TestDevice::Impl
    {
        explicit Impl(std::optional<BindlessDesc> bindless, bool presentation,
                      uint64_t maxStorageRangeBytes, std::optional<MeshShaderLimits> meshShader)
            : gpu{.meshShader = meshShader, .maxStorageRangeBytes = maxStorageRangeBytes},
              surface(presentation ? std::optional{fake::CreateSurface(instance)} : std::nullopt),
              device(tests::CreateDevice(instance, surface ? &*surface : nullptr, bindless))
        {
        }
        fake::Gpu gpu;
        Instance instance = fake::CreateInstance(gpu);
        std::optional<Surface> surface;
        Device device;
    };

    TestDevice::TestDevice(std::optional<BindlessDesc> bindless, bool presentation,
                           uint64_t maxStorageRangeBytes,
                           std::optional<MeshShaderLimits> meshShader)
        : m_Impl(std::make_unique<Impl>(bindless, presentation, maxStorageRangeBytes, meshShader))
    {
    }
    TestDevice::~TestDevice() = default;

    Device& TestDevice::GetDevice()
    {
        return m_Impl->device;
    }

    Swapchain TestDevice::MakeSwapchain(Extent2D extent)
    {
        auto& impl = *m_Impl;
        core::Require(impl.surface.has_value(), "presentation is disabled on this test device");
        return tests::Take(Swapchain::Create(impl.device, impl.device.GetGraphicsQueue(),
                                             *impl.surface, {extent}));
    }

    void TestDevice::FailNextAcquire()
    {
        auto& gpu = m_Impl->gpu;
        gpu.Plan(fake::Operation::Acquire, gpu.CountCalls(fake::Operation::Acquire) + 1,
                 RhiError{"fake acquire", "acquire failed"});
    }

    void TestDevice::SkipNextAcquire(AcquireStatus status)
    {
        auto& gpu = m_Impl->gpu;
        gpu.Plan(fake::Operation::Acquire, gpu.CountCalls(fake::Operation::Acquire) + 1, status);
    }

    void TestDevice::MakeNextAcquireSuboptimal()
    {
        auto& gpu = m_Impl->gpu;
        gpu.Plan(fake::Operation::Acquire, gpu.CountCalls(fake::Operation::Acquire) + 1,
                 fake::SuboptimalAcquire{});
    }

    void TestDevice::MakeNextPresentSuboptimal()
    {
        m_Impl->gpu.Plan(fake::Operation::Present, GetPresentAttempts() + 1,
                         PresentStatus::Suboptimal);
    }

    void TestDevice::InvalidateNextPresent()
    {
        auto& gpu = m_Impl->gpu;
        gpu.Plan(fake::Operation::Present, GetPresentAttempts() + 1, PresentStatus::OutOfDate);
    }

    std::vector<AdapterCandidate>
    TestDevice::QueryWindowAdapters(BindlessDesc limits, std::optional<BindlessDesc> request)
    {
        auto& impl = *m_Impl;
        impl.gpu.bindlessLimits = limits;
        return tests::Take(impl.instance.EnumerateAdapters(
            {.surface = &impl.surface.value(), .bindless = request}));
    }

    void TestDevice::RejectNextPresent()
    {
        auto& gpu = m_Impl->gpu;
        gpu.Plan(fake::Operation::Present, GetPresentAttempts() + 1,
                 detail::NativeNotEnqueued{RhiError{"fake present", "not enqueued"}});
    }

    void TestDevice::FailNextPresent()
    {
        m_Impl->gpu.Plan(fake::Operation::Present, GetPresentAttempts() + 1,
                         detail::NativePresentError{RhiError{"fake present", "failed"}, true});
    }

    size_t TestDevice::GetPresentAttempts() const
    {
        return m_Impl->gpu.presentAttempts;
    }

    void TestDevice::LimitBufferSize(uint64_t bytes)
    {
        m_Impl->gpu.maxBufferSize = bytes;
    }

    void TestDevice::LimitDispatchGroups(std::array<uint32_t, 3> groups)
    {
        m_Impl->gpu.computeLimits.groupCount = groups;
    }

    size_t TestDevice::GetBufferCreationAttempts() const
    {
        return m_Impl->gpu.CountCalls(fake::Operation::CreateBuffer);
    }

    void TestDevice::FailNextBufferCreation(size_t skip, RhiErrorKind kind)
    {
        auto& gpu = m_Impl->gpu;
        gpu.Plan(fake::Operation::CreateBuffer,
                 gpu.CountCalls(fake::Operation::CreateBuffer) + skip + 1,
                 RhiError{"fake buffer", "buffer allocation failed", {}, kind});
    }

    void TestDevice::RejectNextSubmit()
    {
        RejectSubmitAfter(0);
    }

    void TestDevice::RejectSubmitAfter(size_t precedingAttempts)
    {
        auto& gpu = m_Impl->gpu;
        gpu.Plan(fake::Operation::Submit, GetSubmitAttempts() + precedingAttempts + 1,
                 detail::NativeNotEnqueued{RhiError{"fake submit", "not enqueued"}});
    }

    void TestDevice::FailNextPipeline()
    {
        auto& gpu = m_Impl->gpu;
        gpu.Plan(fake::Operation::CreatePipeline,
                 gpu.CountCalls(fake::Operation::CreatePipeline) + 1,
                 RhiError{"fake create pipeline", "pipeline creation failed"});
    }

    const std::vector<DrawArguments>& TestDevice::GetRecordedDraws() const
    {
        return m_Impl->gpu.draws;
    }

    std::span<const DrawMeshIndirectArguments> TestDevice::GetRecordedMeshDraws() const
    {
        return m_Impl->gpu.meshDraws;
    }

    void TestDevice::FailNextBegin(size_t skip)
    {
        auto& gpu = m_Impl->gpu;
        gpu.Plan(fake::Operation::Begin, gpu.CountCalls(fake::Operation::Begin) + skip + 1,
                 RhiError{"fake begin", "recording could not be started"});
    }

    void TestDevice::FailNextTimestampRead()
    {
        auto& gpu = m_Impl->gpu;
        gpu.Plan(fake::Operation::ReadTimestamps,
                 gpu.CountCalls(fake::Operation::ReadTimestamps) + 1,
                 RhiError{"fake timestamps", "read failed"});
    }

    void TestDevice::FailNextTimestampWrite(size_t skip)
    {
        auto& gpu = m_Impl->gpu;
        gpu.Plan(fake::Operation::WriteTimestamp,
                 gpu.CountCalls(fake::Operation::WriteTimestamp) + skip + 1,
                 RhiError{"fake timestamps", "write failed"});
    }

    void TestDevice::SetTimestampProbe(std::function<void()> probe)
    {
        m_Impl->gpu.timestampProbe = std::move(probe);
    }

    void TestDevice::SetTimestampValidBits(uint32_t bits)
    {
        m_Impl->gpu.clock.validBits = bits;
    }

    void TestDevice::SetAfterSubmit(void (*callback)())
    {
        m_Impl->gpu.afterSubmit = callback;
    }

    ObservationCounts TestDevice::GetObservationCounts() const
    {
        const auto& gpu = m_Impl->gpu;
        const auto& live = gpu.live;
        return {gpu.CountCalls(fake::Operation::Query),
                GetWaitAttempts(),
                GetMapAttempts(),
                GetSubmitAttempts(),
                gpu.CountCalls(fake::Operation::CreateTimestampPage),
                gpu.CountCalls(fake::Operation::ReadTimestamps),
                live.timestampPages,
                live.buffers,
                live.textures,
                live.descriptors,
                live.storages};
    }

    std::string TestDevice::GetCommandTrace() const
    {
        std::string trace;
        for (const auto& call : m_Impl->gpu.calls)
        {
            using enum fake::Operation;
            switch (call.operation)
            {
            case ResetTimestamps:
                trace += "reset ";
                break;
            case WriteTimestamp:
                trace += std::to_string(call.value) + " ";
                break;
            case ResolveTimestamps:
                trace += "resolve ";
                break;
            case ReadTimestamps:
                trace += "read ";
                break;
            case Barrier:
                trace += "barrier ";
                break;
            case BeginRendering:
                trace += "begin ";
                break;
            case EndRendering:
                trace += "end ";
                break;
            case Copy:
                trace += "copy ";
                break;
            case Dispatch:
                trace += "dispatch ";
                break;
            case Submit:
                trace += "submit ";
                break;
            default:
                break;
            }
        }
        return trace;
    }

    void TestDevice::FailNextEnd()
    {
        auto& gpu = m_Impl->gpu;
        gpu.Plan(fake::Operation::End, gpu.CountCalls(fake::Operation::End) + 1,
                 RhiError{"fake end", "recording could not be finalized"});
    }

    void TestDevice::FailNextReset(RhiErrorKind kind)
    {
        auto& gpu = m_Impl->gpu;
        gpu.Plan(fake::Operation::Reset, gpu.CountCalls(fake::Operation::Reset) + 1,
                 RhiError{"fake reset", "command storage could not be reset", {}, kind});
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

    void TestDevice::FailNextWrite(RhiErrorKind fault)
    {
        auto& gpu = m_Impl->gpu;
        gpu.Plan(fake::Operation::WriteBuffer, gpu.CountCalls(fake::Operation::WriteBuffer) + 1,
                 RhiError{"fake write", "host write failed", {}, fault});
    }

    void TestDevice::FailNextQuery(RhiErrorKind fault)
    {
        auto& gpu = m_Impl->gpu;
        gpu.Plan(fake::Operation::Query, gpu.CountCalls(fake::Operation::Query) + 1,
                 RhiError{"fake query", "graphics completion could not be queried", {}, fault});
    }

    void TestDevice::FailReadback(uint64_t resource, RhiErrorKind fault, void (*diagnostic)())
    {
        m_Impl->gpu.readbackErrors[resource] = {fault, diagnostic};
    }

    std::span<const uint64_t> TestDevice::GetReadbackIds() const
    {
        return m_Impl->gpu.readbackIds;
    }

    void TestDevice::SetReadbackBytes(uint64_t resource, std::span<const std::byte> bytes)
    {
        m_Impl->gpu.readbackData[resource].assign(bytes.begin(), bytes.end());
    }

    void TestDevice::SetNextReadbackBytes(std::span<const std::byte> bytes)
    {
        m_Impl->gpu.nextReadbackBytes.emplace(bytes.begin(), bytes.end());
    }

    uint64_t TestDevice::GetLastSubmittedValue() const
    {
        return m_Impl->gpu.submitted;
    }
    size_t TestDevice::GetSubmitAttempts() const
    {
        return m_Impl->gpu.CountCalls(fake::Operation::Submit);
    }
    size_t TestDevice::GetRecordedBarrierCount() const
    {
        return m_Impl->gpu.textureBarriers.size() + m_Impl->gpu.bufferBarriers;
    }

    uint64_t TestDevice::GetRecordedBufferCopyBytes() const
    {
        uint64_t bytes = 0;
        for (const auto& call : m_Impl->gpu.calls)
        {
            if (call.operation == fake::Operation::Copy)
            {
                bytes += call.value;
            }
        }
        return bytes;
    }

    size_t TestDevice::GetDispatchAttempts() const
    {
        return m_Impl->gpu.CountCalls(fake::Operation::Dispatch);
    }
    RecordedDispatch TestDevice::GetRecordedDispatch(size_t index) const
    {
        const auto& gpu = m_Impl->gpu;
        const auto& dispatch = gpu.dispatchBindings.at(index);
        const auto& binding = gpu.bindings.at(dispatch.bindings);
        core::Require(dispatch.program && dispatch.program->pushSizeBytes <= binding.push.size(),
                      "Dispatch has no valid compute program");
        const auto& program = *dispatch.program;
        return {gpu.dispatches.at(index),
                program.threads,
                program.entry,
                program.bytes,
                {binding.push.begin(), binding.push.begin() + program.pushSizeBytes},
                binding.constants ? binding.constants->bytes : std::vector<std::byte>{},
                binding.targets};
    }
    size_t TestDevice::GetBeginAttempts() const
    {
        return m_Impl->gpu.CountCalls(fake::Operation::Begin);
    }
    size_t TestDevice::GetWriteAttempts() const
    {
        return m_Impl->gpu.CountCalls(fake::Operation::WriteBuffer);
    }
    size_t TestDevice::GetWaitAttempts() const
    {
        return m_Impl->gpu.CountCalls(fake::Operation::Wait);
    }
    size_t TestDevice::GetMapAttempts() const
    {
        return m_Impl->gpu.CountCalls(fake::Operation::Map);
    }
    bool TestDevice::RetainsNativeDevice() const
    {
        return m_Impl->gpu.retainDevice;
    }
    std::span<const std::byte> TestDevice::GetRecordedConstantBytes(size_t command) const
    {
        const auto& constants = m_Impl->gpu.bindings.at(command).constants;
        return constants ? std::span<const std::byte>{constants->bytes}
                         : std::span<const std::byte>{};
    }
    std::vector<std::vector<uint32_t>> TestDevice::GetRecordedDescriptorIndices() const
    {
        std::vector<std::vector<uint32_t>> indices;
        for (const auto& bindings : m_Impl->gpu.bindings)
        {
            auto& command = indices.emplace_back();
            for (const auto& descriptor : bindings.descriptors)
            {
                command.push_back(descriptor.index);
            }
        }
        return indices;
    }

    bool TestDevice::HasBackendViolations() const
    {
        return !m_Impl->gpu.violations.empty();
    }
}
