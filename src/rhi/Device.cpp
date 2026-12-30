#include "RhiImpl.h"

#include <origo/core/CheckedArithmetic.h>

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

    uint64_t detail::TakeDeviceId()
    {
        static std::atomic<uint64_t> next{1};
        auto id = next.load(std::memory_order_relaxed);
        while (id)
        {
            if (next.compare_exchange_weak(id, id + 1, std::memory_order_relaxed))
            {
                return id;
            }
        }
        return 0;
    }

    RhiError detail::UsageError(const char* operation, const char* message)
    {
        return {operation, message, {}, RhiErrorKind::InvalidUsage};
    }

    bool detail::IsColorTexture(const TextureDesc& desc)
    {
        return desc.format == TextureFormat::Rgba8Unorm && desc.width && desc.height;
    }

    bool detail::IsTextureShape(const TextureDesc& desc)
    {
        return desc.width && desc.height && desc.mipCount &&
               desc.mipCount <=
                   static_cast<uint32_t>(std::bit_width(std::max(desc.width, desc.height))) &&
               desc.layerCount && desc.layerCount <= UINT16_MAX;
    }

    uint64_t detail::GetCopySize(Extent2D extent, uint32_t rowPitchBytes)
    {
        return static_cast<uint64_t>(extent.height - 1) * rowPitchBytes +
               GetRgba8RowBytes(extent.width);
    }

    Device::Impl::Impl(Instance::Impl& owner, detail::CreatedDevice created, bool presentation,
                       uint64_t id)
        : instance(owner), backend(std::move(created.backend)), adapter(std::move(created.info)),
          presentation(presentation), resources(*this, id),
          graphics(std::make_unique<Queue::Impl>(*this))
    {
        if (created.bindless)
        {
            descriptors.emplace(*this, id, std::move(created.bindless));
        }
    }

    RhiError Device::Impl::RememberFault(RhiError error)
    {
        LatchFault(error);
        return error;
    }

    bool Device::Impl::LatchFaultKind(RhiErrorKind kind) noexcept
    {
        if (!fault && (kind == RhiErrorKind::DeviceLost || kind == RhiErrorKind::ExecutionUnknown))
        {
            // Latch the terminal state without copying strings. Never let a failed diagnostic
            // send the caller back through the abandoned-list reset path.
            firstFault.kind = kind;
            fault = &firstFault;
            if (kind == RhiErrorKind::ExecutionUnknown)
            {
                RetainNativeUntilExit();
            }
            else
            {
                resources.lost = true;
                if (!drained || !descriptors)
                {
                    resources.Collect();
                }
            }
            return true;
        }
        return false;
    }

    void Device::Impl::LatchFault(const RhiError& error)
    {
        if (LatchFaultKind(error.kind))
        {
            try
            {
                auto description = error;
                firstFault = std::move(description);
            }
            catch (const std::bad_alloc&)
            {
                // Keep the first kind even if only the original caller gets the details.
            }
        }
    }

    std::optional<RhiError> Device::Impl::Drain()
    try
    {
        drained = true;
        auto& queue = *graphics.m_Impl;
        const auto describe = [&](RhiError error)
        {
            detail::AppendShutdownContext(error, [&] { queue.AppendCompletion(error); });
            return error;
        };
        if (fault)
        {
            if (fault->kind == RhiErrorKind::ExecutionUnknown)
            {
                RetainNativeUntilExit();
            }
            return describe(*fault);
        }
        if (const auto submitted = queue.LastSubmitted())
        {
            auto waited =
                queue.WaitNative(submitted, detail::kGraphicsWaitTimeoutNs, "device shutdown");
            if (auto* error = std::get_if<RhiError>(&waited))
            {
                if (error->kind != RhiErrorKind::DeviceLost)
                {
                    RetainNativeUntilExit();
                }
                return describe(std::move(*error));
            }
            if (std::get<CompletionStatus>(waited) == CompletionStatus::Timeout)
            {
                RetainNativeUntilExit();
                return describe(queue.DescribeTimeout("device shutdown: graphics timeline"));
            }
        }
        return {};
    }

    catch (...)
    {
        // A child may already be isolated. A second diagnostic failure must not
        // release its parents or turn an unconfirmed device wait into completion.
        if (!fault || fault->kind != RhiErrorKind::DeviceLost)
        {
            RetainNativeUntilExit();
        }
        throw;
    }

    void Device::Impl::RetainNativeUntilExit()
    {
        // A child may already have abandoned its native handles. Keep its parents alive
        // even if a later wait succeeds or confirms device loss.
        if (resources.retained)
        {
            return;
        }
        resources.retained = true;
        if (descriptors)
        {
            descriptors->RetainNativeUntilExit();
        }
        backend->RetainNativeUntilExit();
        instance->backend->RetainNativeUntilExit();
    }

    Device::Impl::~Impl()
    {
        CheckThread();
        ORIGO_DEV_ASSERT(liveChildren == 0 && !graphics.m_Impl->HasPendingBatch());
        if (!drained)
        {
            try
            {
                if (const auto error = Drain())
                {
                    std::fprintf(stderr, "device teardown: completion unconfirmed (%s: %s)\n",
                                 error->operation.c_str(), error->message.c_str());
                }
            }
            catch (...)
            {
                std::fputs("device teardown: completion unconfirmed (drain threw)\n", stderr);
            }
        }
        if (descriptors)
        {
            graphics.m_Impl->ReleaseStorageForShutdown();
            resources.CollectPipelines();
            descriptors->Close();
            resources.Collect();
            descriptors.reset();
        }
    }

    Device::Device(std::unique_ptr<Impl> impl) : m_Impl(std::move(impl))
    {
    }
    Device::Device(Device&&) noexcept = default;
    Device::~Device() = default;

    std::optional<RhiError> Device::Shutdown() &&
    {
        if (!m_Impl)
        {
            return detail::UsageError("device shutdown", "no device");
        }
        m_Impl->CheckThread();
        if (m_Impl->liveChildren || m_Impl->graphics.m_Impl->HasPendingBatch())
        {
            return detail::UsageError("device shutdown",
                                      "resources or a pending command list still exist");
        }
        auto impl = std::move(m_Impl);
        return impl->Drain();
    }

    const AdapterInfo& Device::GetAdapterInfo() const
    {
        m_Impl->CheckThread();
        return m_Impl->adapter;
    }

    std::optional<RhiErrorKind> Device::GetFaultKind() const noexcept
    {
        m_Impl->CheckThread();
        return m_Impl->fault ? std::optional{m_Impl->fault->kind} : std::nullopt;
    }

    Queue& Device::GetGraphicsQueue()
    {
        m_Impl->CheckThread();
        return m_Impl->graphics;
    }

    uint64_t Device::GetMaxBufferSize() const
    {
        m_Impl->CheckThread();
        return m_Impl->backend->MaxBufferSize();
    }

    std::array<uint32_t, 3> Device::GetMaxDispatchGroups() const
    {
        m_Impl->CheckThread();
        return m_Impl->backend->GetComputeLimits().groupCount;
    }

    std::variant<CopyFootprint, RhiError> Device::GetCopyFootprint(const TextureDesc& desc,
                                                                   uint32_t rowPitchAlignment) const
    {
        return GetCopyFootprint(desc, TextureSubresource{}, rowPitchAlignment);
    }

    std::variant<CopyFootprint, RhiError> Device::GetCopyFootprint(const TextureDesc& desc,
                                                                   TextureSubresource subresource,
                                                                   uint32_t rowPitchAlignment) const
    {
        m_Impl->CheckThread();
        const auto& backend = *m_Impl->backend;
        const auto extent = backend.MaxColorExtent();
        constexpr const char* operation = "query copy footprint";
        if (!detail::IsColorTexture(desc) || !detail::IsTextureShape(desc) ||
            desc.width > extent.width || desc.height > extent.height ||
            !detail::Contains(desc, subresource))
        {
            return detail::UsageError(operation, "unsupported texture description");
        }
        if (!std::has_single_bit(rowPitchAlignment))
        {
            return detail::UsageError(operation, "row alignment must be a nonzero power of two");
        }
        const uint32_t alignment = std::max(backend.CopyRowAlignment(), rowPitchAlignment);
        const auto mipExtent = GetMipExtent(desc, subresource.mip);
        const uint64_t rowBytes = GetRgba8RowBytes(mipExtent.width);
        const auto rowPitch = core::TryAlignUp(rowBytes, alignment);
        if (!rowPitch || *rowPitch > backend.MaxCopyRowPitch())
        {
            return detail::UsageError(operation, "row pitch exceeds the backend limit");
        }
        const auto pitch = static_cast<uint32_t>(*rowPitch);
        return CopyFootprint{pitch, alignment, backend.CopyOffsetAlignment(),
                             detail::GetCopySize(mipExtent, pitch)};
    }
}
