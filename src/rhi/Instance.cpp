#include "RhiImpl.h"

#include "BindlessLimits.h"

#include <origo/core/Platform.h>

#include <bit>
#include <format>

namespace origo::rhi
{
    namespace
    {
        bool IsBindlessRequestValid(const BindlessDesc& request)
        {
            return request.resourceCapacity >= detail::kMinResourceCapacity &&
                   request.samplerCapacity >= detail::kMinSamplerCapacity;
        }

        RhiError InvalidBindlessCapacity(const char* operation)
        {
            return {operation,
                    std::format("bindless needs at least {} resource and {} sampler slots",
                                detail::kMinResourceCapacity, detail::kMinSamplerCapacity),
                    {},
                    RhiErrorKind::InvalidUsage};
        }

        bool MatchesBindlessRequest(const BindlessInfo& info, const BindlessDesc& request)
        {
            return info.meshShader.has_value() == request.meshShader &&
                   info.resourceCapacity == request.resourceCapacity &&
                   info.samplerCapacity == request.samplerCapacity &&
                   (info.strategy == BindlessStrategy::VulkanMutableV1 ||
                    info.strategy == BindlessStrategy::D3d12DirectV1) &&
                   std::has_single_bit(info.storageOffsetAlignmentBytes) &&
                   std::has_single_bit(info.constantOffsetAlignmentBytes) &&
                   info.maxStorageRangeBytes >= sizeof(uint32_t) &&
                   info.maxConstantRangeBytes >= detail::kPassConstantRangeGranularityBytes;
        }

        std::variant<std::unique_ptr<detail::InstanceBackend>, RhiError>
        CreateBackend(const InstanceDesc& desc)
        {
#if !ORIGO_RHI_HAS_PRESENTATION
            if (desc.presentation &&
                ((desc.backend == BackendKind::Vulkan && ORIGO_RHI_HAS_VULKAN) ||
                 (desc.backend == BackendKind::D3D12 && ORIGO_RHI_HAS_D3D12)))
            {
                return RhiError{
                    "instance creation", "presentation requires a window implementation", {}};
            }
#endif
            switch (desc.backend)
            {
            case BackendKind::Vulkan:
#if ORIGO_RHI_HAS_VULKAN
                return detail::CreateVulkanInstance(desc);
#else
                return RhiError{
                    "instance creation", "Vulkan backend is disabled in this build", {}};
#endif
            case BackendKind::D3D12:
#if ORIGO_RHI_HAS_D3D12
                return detail::CreateD3D12Instance(desc);
#elif ORIGO_PLATFORM(WINDOWS)
                return RhiError{"instance creation", "D3D12 backend is disabled in this build", {}};
#else
                return RhiError{"instance creation", "D3D12 is available only on Windows", {}};
#endif
            }
            return detail::UsageError("instance creation", "unknown backend");
        }
    }

    std::variant<std::vector<AdapterCandidate>, RhiError>
    detail::InstanceBackend::EnumerateBindless(const SurfaceBackend* surface, const BindlessDesc&)
    {
        auto result = Enumerate(surface);
        if (auto* candidates = std::get_if<std::vector<AdapterCandidate>>(&result))
        {
            for (auto& candidate : *candidates)
            {
                candidate.rejectionReasons.emplace_back("the backend does not support bindless");
            }
        }
        return result;
    }

    std::variant<detail::CreatedDevice, AdapterRejection, RhiError>
    detail::InstanceBackend::CreateBindlessDevice(uint32_t, const SurfaceBackend*,
                                                  const BindlessDesc&)
    {
        return AdapterRejection{{"the backend does not support bindless"}};
    }

    Instance::Impl::~Impl()
    {
        CheckThread();
        ORIGO_DEV_ASSERT(borrowers.live == 0);
    }

    void Instance::Impl::CheckThread() const
    {
        ORIGO_DEV_ASSERT(ownerThread == std::this_thread::get_id());
    }

    Instance InstanceAssembly::Assemble(BackendKind kind,
                                        std::unique_ptr<detail::InstanceBackend> backend)
    {
        return Instance(std::make_unique<Instance::Impl>(kind, std::move(backend)));
    }

    detail::InstanceBackend& InstanceAssembly::GetBackend(Instance& instance)
    {
        instance.m_Impl->CheckThread();
        return *instance.m_Impl->backend;
    }

    Instance::Instance(std::unique_ptr<Impl> impl) : m_Impl(std::move(impl))
    {
    }
    Instance::Instance(Instance&&) noexcept = default;
    Instance::~Instance() = default;

    std::variant<Instance, RhiError> Instance::Create(const InstanceDesc& desc)
    {
        auto backend = CreateBackend(desc);
        if (auto* error = std::get_if<RhiError>(&backend))
        {
            return std::move(*error);
        }
        return InstanceAssembly::Assemble(
            desc.backend, std::get<std::unique_ptr<detail::InstanceBackend>>(std::move(backend)));
    }

    BackendKind Instance::GetBackendKind() const
    {
        m_Impl->CheckThread();
        return m_Impl->kind;
    }

    const std::vector<BackendDetail>& Instance::GetBackendDetails() const
    {
        m_Impl->CheckThread();
        return m_Impl->backend->GetBackendDetails();
    }

    std::variant<std::vector<AdapterCandidate>, RhiError>
    Instance::EnumerateAdapters(const AdapterQuery& query)
    {
        auto& owner = *m_Impl;
        owner.CheckThread();
        if (query.bindless && !IsBindlessRequestValid(*query.bindless))
        {
            return InvalidBindlessCapacity("enumerate adapters");
        }
        const detail::SurfaceBackend* surface = nullptr;
        if (query.surface)
        {
            const auto& target = *query.surface->m_Impl;
            if (&*target.instance != &owner)
            {
                return detail::UsageError("enumerate adapters",
                                          "the surface comes from another instance");
            }
            surface = target.backend.get();
        }
        auto result = query.bindless ? owner.backend->EnumerateBindless(surface, *query.bindless)
                                     : owner.backend->Enumerate(surface);
        if (auto* candidates = std::get_if<std::vector<AdapterCandidate>>(&result))
        {
            owner.enumeration = detail::TakeObjectId();
            owner.adapterCount = candidates->size();
            for (uint32_t index = 0; index < candidates->size(); ++index)
            {
                (*candidates)[index].id = AdapterId(owner.enumeration, index);
            }
        }
        return result;
    }

    std::variant<Device, AdapterRejection, RhiError>
    Instance::CreateDevice(const AdapterId& adapter, const DeviceDesc& desc)
    {
        auto& owner = *m_Impl;
        owner.CheckThread();
        if (desc.bindless && !IsBindlessRequestValid(*desc.bindless))
        {
            return InvalidBindlessCapacity("create device");
        }
        if (adapter.m_Enumeration != owner.enumeration || adapter.m_Index >= owner.adapterCount)
        {
            return detail::UsageError("create device",
                                      "the adapter is not from this instance's latest enumeration");
        }
        const detail::SurfaceBackend* surface = nullptr;
        if (desc.presentation)
        {
            const auto& target = *desc.presentation->m_Impl;
            if (&*target.instance != &owner)
            {
                return detail::UsageError("create device",
                                          "the presentation surface comes from another instance");
            }
            surface = target.backend.get();
        }
        auto result = desc.bindless ? owner.backend->CreateBindlessDevice(adapter.m_Index, surface,
                                                                          *desc.bindless)
                                    : owner.backend->CreateDevice(adapter.m_Index, surface);
        if (auto* error = std::get_if<RhiError>(&result))
        {
            return std::move(*error);
        }
        if (auto* rejected = std::get_if<AdapterRejection>(&result))
        {
            return std::move(*rejected);
        }
        auto& created = std::get<detail::CreatedDevice>(result);
        if (desc.bindless.has_value() != static_cast<bool>(created.bindless) ||
            (created.bindless &&
             !MatchesBindlessRequest(created.bindless->GetInfo(), *desc.bindless)))
        {
            return RhiError{"create device", "backend bindless storage does not match the request"};
        }
        const auto deviceId = detail::TakeDeviceId();
        if (!deviceId)
        {
            return RhiError{"create device", "device identities are exhausted"};
        }
        auto device =
            std::make_unique<Device::Impl>(owner, std::move(created), surface != nullptr, deviceId);
        if (device->descriptors)
        {
            if (auto error = device->descriptors->Initialize())
            {
                return std::move(*error);
            }
        }
        return Device(std::move(device));
    }
}
