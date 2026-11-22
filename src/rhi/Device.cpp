#include "RhiState.h"

#include <algorithm>
#include <atomic>
#include <bit>
#include <cstdio>

namespace origo::rhi
{
    uint64_t detail::TakeObjectId()
    {
        static std::atomic<uint64_t> next{1};
        return next.fetch_add(1, std::memory_order_relaxed);
    }

    RhiError detail::UsageError(const char* operation, const char* message)
    {
        return {operation, message, {}, RhiErrorKind::InvalidUsage};
    }

    bool detail::IsColorTexture(const TextureDesc& desc)
    {
        return desc.format == TextureFormat::Rgba8Unorm && desc.width && desc.height;
    }

    uint64_t detail::GetCopySize(const TextureDesc& desc, uint32_t rowPitchBytes)
    {
        return static_cast<uint64_t>(desc.height - 1) * rowPitchBytes +
               static_cast<uint64_t>(desc.width) * kRgba8BytesPerTexel;
    }

    std::variant<CopyFootprint, RhiError>
    detail::DescribeCopyFootprint(const DeviceBackend& backend, const TextureDesc& desc,
                                  uint32_t rowPitchAlignment)
    {
        const auto extent = backend.MaxColorExtent();
        constexpr const char* operation = "query copy footprint";
        if (!IsColorTexture(desc) || desc.width > extent.width || desc.height > extent.height)
        {
            return UsageError(operation, "unsupported texture description");
        }
        if (!std::has_single_bit(rowPitchAlignment))
        {
            return UsageError(operation, "row alignment must be a nonzero power of two");
        }
        constexpr uint32_t texelBytes = kRgba8BytesPerTexel;
        const uint32_t alignment = std::max(backend.CopyRowAlignment(), rowPitchAlignment);
        const uint64_t rowBytes = static_cast<uint64_t>(desc.width) * texelBytes;
        const uint64_t rowPitch = (rowBytes + alignment - 1) & ~(uint64_t{alignment} - 1);
        if (rowPitch > backend.MaxCopyRowPitch())
        {
            return UsageError(operation, "row pitch exceeds the backend limit");
        }
        const auto pitch = static_cast<uint32_t>(rowPitch);
        return CopyFootprint{pitch, alignment, backend.CopyOffsetAlignment(),
                             GetCopySize(desc, pitch)};
    }

    Device::State::State(Instance::State& owner, detail::CreatedDevice created, bool presentation)
        : instance(owner), backend(std::move(created.backend)), adapter(std::move(created.info)),
          presentation(presentation), graphics(std::make_unique<Queue::State>(*this))
    {
    }

    RhiError Device::State::RememberFault(RhiError error)
    {
        if (!fault && (error.kind == RhiErrorKind::DeviceLost ||
                       error.kind == RhiErrorKind::ExecutionUnknown))
        {
            fault = error;
        }
        return error;
    }

    std::optional<RhiError> Device::State::Drain()
    {
        drained = true;
        auto& queue = *graphics.m_State;
        if (fault)
        {
            if (fault->kind == RhiErrorKind::ExecutionUnknown)
            {
                RetainNativeUntilExit();
            }
            return queue.DescribeCompletion(*fault);
        }
        if (queue.submitted)
        {
            auto waited = queue.WaitNative(queue.submitted, detail::kGraphicsWaitTimeoutNs,
                                           detail::WaitKind::Shutdown, "device shutdown");
            if (const auto* error = std::get_if<RhiError>(&waited))
            {
                if (error->kind != RhiErrorKind::DeviceLost)
                {
                    RetainNativeUntilExit();
                }
                return queue.DescribeCompletion(*error);
            }
            if (std::get<CompletionStatus>(waited) == CompletionStatus::Timeout)
            {
                RetainNativeUntilExit();
                return queue.DescribeCompletion(
                    queue.backend.DescribeTimeout("device shutdown: graphics timeline"));
            }
        }
        return {};
    }

    void Device::State::RetainNativeUntilExit()
    {
        // A child may already have abandoned its native handles. Keep its parents alive
        // even if a later wait succeeds or confirms device loss.
        backend->RetainNativeUntilExit();
        instance->backend->RetainNativeUntilExit();
    }

    Device::State::~State()
    {
        CheckThread();
        ORIGO_DEV_ASSERT(liveChildren == 0 && !graphics.m_State->pending);
        if (!drained)
        {
            // Only real results decide whether native objects can be freed.
            backend->DisableSimulation();
            if (const auto error = Drain())
            {
                // The checks treat this marker as a failure: real results could not confirm
                // completion either.
                std::fprintf(stderr, "device teardown: completion unconfirmed (%s: %s)\n",
                             error->operation.c_str(), error->message.c_str());
            }
        }
    }

    Device::Device(std::unique_ptr<State> state) : m_State(std::move(state))
    {
    }
    Device::Device(Device&&) noexcept = default;
    Device::~Device() = default;

    std::optional<RhiError> Device::Shutdown() &&
    {
        if (!m_State)
        {
            return detail::UsageError("device shutdown", "no device");
        }
        m_State->CheckThread();
        if (m_State->liveChildren || m_State->graphics.m_State->pending)
        {
            return detail::UsageError("device shutdown",
                                      "resources or a pending command list still exist");
        }
        auto state = std::move(m_State);
        return state->Drain();
    }

    const AdapterInfo& Device::GetAdapterInfo() const
    {
        m_State->CheckThread();
        return m_State->adapter;
    }

    Queue& Device::GetGraphicsQueue()
    {
        m_State->CheckThread();
        return m_State->graphics;
    }

    std::variant<CopyFootprint, RhiError> Device::GetCopyFootprint(const TextureDesc& desc,
                                                                   uint32_t rowPitchAlignment) const
    {
        m_State->CheckThread();
        return detail::DescribeCopyFootprint(*m_State->backend, desc, rowPitchAlignment);
    }
}
