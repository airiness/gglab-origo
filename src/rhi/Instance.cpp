#include "RhiImpl.h"

#include <origo/core/Platform.h>

namespace origo::rhi
{
    namespace
    {
        std::variant<std::unique_ptr<detail::InstanceBackend>, RhiError>
        CreateBackend(const InstanceDesc& desc)
        {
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
        if (query.colorReadback && !detail::IsColorTexture(*query.colorReadback))
        {
            return detail::UsageError("enumerate adapters",
                                      "unsupported readback texture description");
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
        auto result = owner.backend->Enumerate(surface, query.colorReadback);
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
        if (desc.colorReadback && !detail::IsColorTexture(*desc.colorReadback))
        {
            return detail::UsageError("create device", "unsupported readback texture description");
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
        auto result = owner.backend->CreateDevice(adapter.m_Index, surface, desc.colorReadback);
        if (auto* error = std::get_if<RhiError>(&result))
        {
            return std::move(*error);
        }
        if (auto* rejected = std::get_if<AdapterRejection>(&result))
        {
            return std::move(*rejected);
        }
        const auto deviceId = detail::TakeDeviceId();
        if (!deviceId)
        {
            return RhiError{"create device", "device identities are exhausted"};
        }
        return Device(std::make_unique<Device::Impl>(
            owner, std::get<detail::CreatedDevice>(std::move(result)), surface != nullptr,
            deviceId));
    }
}
