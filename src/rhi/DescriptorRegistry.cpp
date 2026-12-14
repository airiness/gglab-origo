#include "RhiImpl.h"

#include "BindlessLimits.h"

#include <origo/core/CheckedArithmetic.h>

#include <algorithm>
#include <format>
#include <utility>

namespace origo::rhi::detail
{
    DeviceDescriptors::Pool::Pool(uint32_t capacity, uint32_t reserved)
        : capacity(capacity), reserved(reserved)
    {
        // Built-in samplers take the first available slots during initialization.
        free.reserve(capacity - kReservedResourceSlots);
        for (uint32_t index = capacity - 1; index != kNullDescriptorSlot; --index)
        {
            free.push_back(index);
        }
    }

    uint32_t DeviceDescriptors::Pool::Take()
    {
        const auto index = free.back();
        free.pop_back();
        return index;
    }

    void DeviceDescriptors::Pool::Publish()
    {
        ++active;
#if ORIGO_DEVELOPMENT_BUILD
        peak = std::max(peak, active + retiring);
#endif
    }

    void DeviceDescriptors::Pool::Retire()
    {
        --active;
        ++retiring;
    }

    void DeviceDescriptors::Pool::Release(uint32_t index) noexcept
    {
        ORIGO_DEV_ASSERT(index != kNullDescriptorSlot && free.size() < free.capacity());
        free.push_back(index);
    }

    DeviceDescriptors::DeviceDescriptors(Device::Impl& owner, uint64_t id,
                                         std::unique_ptr<BindlessBackend> backend)
        : m_Owner(owner), m_Backend(std::move(backend)), m_Info(m_Backend->GetInfo()),
          m_Registry(id), m_Resources(m_Info.resourceCapacity, kReservedResourceSlots),
          m_Samplers(m_Info.samplerCapacity, kReservedSamplerSlots)
    {
        m_Info.constantOffsetAlignmentBytes =
            std::max(m_Info.constantOffsetAlignmentBytes, kPassConstantOffsetAlignmentBytes);
        m_Info.maxConstantRangeBytes = std::min(m_Info.maxConstantRangeBytes,
                                                uint64_t{shader::bindless::kMaxPassConstantBytes});
    }

    std::optional<RhiError> DeviceDescriptors::Initialize()
    {
        for (const auto& builtin : kBuiltinSamplers)
        {
            const auto key = *GetSamplerKey(builtin.desc);
            DescriptorSlot slot;
            slot.kind = DescriptorKind::Sampler;
            slot.builtin = true;
            slot.samplerKey = key;
            slot.debugName = builtin.name;
            auto published = Publish(std::move(slot), "create built-in sampler", &builtin.desc);
            if (auto* error = std::get_if<RhiError>(&published))
            {
                return std::move(*error);
            }
            m_SamplerCache[key] = std::get<DescriptorIdentity>(published);
        }
        return {};
    }

    DeviceDescriptors::Pool& DeviceDescriptors::GetPool(DescriptorKind kind)
    {
        return kind == DescriptorKind::Sampler ? m_Samplers : m_Resources;
    }

    std::variant<DescriptorIdentity, RhiError>
    DeviceDescriptors::Publish(DescriptorSlot slot, const char* operation,
                               const SamplerDesc* sampler)
    {
        auto& pool = GetPool(slot.kind);
        if (pool.free.empty())
        {
#if ORIGO_DEVELOPMENT_BUILD
            ++pool.exhaustions;
#endif
            const auto* name = slot.kind == DescriptorKind::Sampler ? "sampler" : "resource";
            return RhiError{operation,
                            std::format("{} descriptor pool exhausted (capacity {}, retiring {})",
                                        name, pool.capacity, pool.retiring),
                            {},
                            RhiErrorKind::OutOfDescriptors};
        }
        const auto identityIndex = m_Registry.Reserve();
        if (!identityIndex)
        {
            return RhiError{operation, "descriptor identities are exhausted"};
        }
        slot.physicalIndex = pool.Take();
        if (auto* target = slot.Target())
        {
            ++target->descriptorPins;
        }

        BindlessBackend::WriteResult written;
        if (slot.buffer)
        {
            written = m_Backend->WriteBuffer(slot.physicalIndex, slot.kind, *slot.buffer->backend,
                                             slot.range, slot.strideBytes);
        }
        else if (slot.texture)
        {
            written = m_Backend->WriteTexture(slot.physicalIndex, *slot.texture->backend, slot.mip);
        }
        else
        {
            written = m_Backend->WriteSampler(slot.physicalIndex, *sampler);
        }
        if (auto* error = std::get_if<RhiError>(&written))
        {
            auto failure = m_Owner.RememberFault(std::move(*error));
            if (!m_Owner.resources.retained)
            {
                ReleasePayload(slot);
                m_Registry.Discard(identityIndex);
                pool.Release(slot.physicalIndex);
            }
            return failure;
        }
        slot.payload = std::get<std::unique_ptr<DescriptorBackend>>(std::move(written));
        pool.Publish();
        return m_Registry.Publish(identityIndex, std::move(slot));
    }

    std::variant<DescriptorOwner, RhiError>
    DeviceDescriptors::CreateView(TextureHandle handle, uint32_t mip, std::string_view debugName)
    {
        constexpr const char* operation = "create sampled texture view";
        auto* texture = m_Owner.resources.textures.Find(handle);
        if (!texture || texture->swapchainImage ||
            texture->desc.format != TextureFormat::Rgba8Unorm || texture->desc.layerCount != 1 ||
            mip >= texture->desc.mipCount ||
            !core::HasAnyFlags(texture->desc.usage, TextureUsage::Sampled))
        {
            return UsageError(operation,
                              "expected a mip of a live single-layer sampled RGBA8 texture");
        }
        DescriptorSlot slot;
        slot.kind = DescriptorKind::SampledTexture;
        slot.texture = texture;
        slot.mip = mip;
        slot.debugName = debugName.empty() ? std::string_view(texture->desc.debugName) : debugName;
        auto result = Publish(std::move(slot), operation);
        if (auto* error = std::get_if<RhiError>(&result))
        {
            return std::move(*error);
        }
        return DescriptorOwner(*this, std::get<DescriptorIdentity>(result));
    }

    std::variant<DescriptorOwner, RhiError>
    DeviceDescriptors::CreateView(DescriptorKind kind, BufferHandle handle, BufferRange range,
                                  uint32_t strideBytes, std::string_view debugName)
    {
        constexpr const char* operation = "create buffer view";
        const bool uav = kind == DescriptorKind::StructuredBufferUav;
        const bool raw = kind == DescriptorKind::RawBufferSrv;
        auto* buffer = m_Owner.resources.buffers.Find(handle);
        if (!buffer ||
            (buffer->desc.memoryUsage != MemoryUsage::GpuOnly &&
             (uav || buffer->desc.memoryUsage != MemoryUsage::Dynamic)) ||
            !core::HasAnyFlags(buffer->desc.usage,
                               uav ? BufferUsage::ShaderReadWrite : BufferUsage::ShaderRead))
        {
            return UsageError(operation,
                              "buffer handle, memory or usage is incompatible with the view");
        }
        if (!raw && (strideBytes < sizeof(uint32_t) ||
                     strideBytes > BindlessInfo::kMaxStructuredViewStrideBytes ||
                     strideBytes % sizeof(uint32_t)))
        {
            return UsageError(operation, "unsupported structured buffer stride");
        }
        const auto elementBytes = raw ? sizeof(uint32_t) : strideBytes;
        if (range.sizeBytes == 0 ||
            !core::ContainsByteRange(buffer->desc.sizeBytes, range.offsetBytes, range.sizeBytes) ||
            range.offsetBytes % m_Info.storageOffsetAlignmentBytes ||
            range.offsetBytes % (raw ? kRawViewOffsetAlignmentBytes : elementBytes) ||
            range.sizeBytes % elementBytes || range.sizeBytes > m_Info.maxStorageRangeBytes ||
            range.sizeBytes / elementBytes > std::numeric_limits<uint32_t>::max())
        {
            return UsageError(operation, "invalid buffer view range or alignment");
        }
        DescriptorSlot slot;
        slot.kind = kind;
        slot.buffer = buffer;
        slot.range = range;
        slot.strideBytes = strideBytes;
        slot.debugName = debugName.empty() ? std::string_view(buffer->desc.debugName) : debugName;
        auto result = Publish(std::move(slot), operation);
        if (auto* error = std::get_if<RhiError>(&result))
        {
            return std::move(*error);
        }
        return DescriptorOwner(*this, std::get<DescriptorIdentity>(result));
    }

    std::optional<size_t> DeviceDescriptors::GetSamplerKey(const SamplerDesc& desc)
    {
        const auto validAddress = [](SamplerAddress mode)
        { return mode == SamplerAddress::Clamp || mode == SamplerAddress::Repeat; };
        if ((desc.filter != SamplerFilter::Point && desc.filter != SamplerFilter::Linear) ||
            !validAddress(desc.addressU) || !validAddress(desc.addressV))
        {
            return {};
        }
        return (desc.filter == SamplerFilter::Linear ? kLinearFilterBit : 0) |
               (desc.addressU == SamplerAddress::Repeat ? kRepeatUBit : 0) |
               (desc.addressV == SamplerAddress::Repeat ? kRepeatVBit : 0);
    }

    std::variant<DescriptorOwner, RhiError>
    DeviceDescriptors::AcquireSampler(const SamplerDesc& desc)
    {
        constexpr const char* operation = "acquire sampler";
        const auto key = GetSamplerKey(desc);
        if (!key)
        {
            return UsageError(operation, "unsupported sampler parameters");
        }
        auto& identity = m_SamplerCache[*key];
        if (auto* existing = m_Registry.Find(identity))
        {
            ++existing->leases;
        }
        else
        {
            DescriptorSlot slot;
            slot.kind = DescriptorKind::Sampler;
            slot.samplerKey = *key;
            slot.leases = 1;
            auto result = Publish(std::move(slot), operation, &desc);
            if (auto* error = std::get_if<RhiError>(&result))
            {
                return std::move(*error);
            }
            identity = std::get<DescriptorIdentity>(result);
        }
        return DescriptorOwner(*this, identity);
    }

    std::variant<DescriptorIdentity, RhiError>
    DeviceDescriptors::GetBuiltinSampler(BuiltinSampler sampler) const
    {
        const auto builtin =
            std::ranges::find(kBuiltinSamplers, sampler, &BuiltinSamplerEntry::sampler);
        if (builtin != kBuiltinSamplers.end())
        {
            return m_SamplerCache[*GetSamplerKey(builtin->desc)];
        }
        return UsageError("get built-in sampler", "unknown sampler");
    }

    DescriptorSlot* DeviceDescriptors::Find(DescriptorKind kind, DescriptorIdentity identity)
    {
        auto* slot = m_Registry.Find(identity);
        if (!slot || slot->kind != kind ||
            (slot->Target() && slot->Target()->state != ResourceState::Live))
        {
            return nullptr;
        }
        return slot;
    }

    void DeviceDescriptors::Release(DescriptorIdentity identity) noexcept
    {
        m_Owner.CheckThread();
        auto& slot = m_Registry.BorrowedSlot(identity);
        --m_Owner.liveChildren;
        if (slot.kind == DescriptorKind::Sampler)
        {
            ORIGO_DEV_ASSERT(slot.leases != 0);
            --slot.leases;
            if (slot.leases || slot.builtin)
            {
                return;
            }
            m_SamplerCache[slot.samplerKey] = {};
        }
        GetPool(slot.kind).Retire();
        auto& resources = m_Owner.resources;
        const auto completed = resources.ReclaimThrough();
        const auto* target = slot.Target();
        m_Registry.Retire(identity, completed,
                          [this](DescriptorSlot& retired) { Reclaim(retired); });
        // A retiring resource can become reclaimable when its last view drops its pin.
        if (completed && target && target->state == ResourceState::Retiring &&
            !target->descriptorPins)
        {
            resources.CollectResources(*completed);
        }
    }

    void DeviceDescriptors::ReleasePayload(DescriptorSlot& slot) noexcept
    {
        slot.payload.reset();
        if (auto* target = slot.Target())
        {
            ORIGO_DEV_ASSERT(target->descriptorPins != 0);
            --target->descriptorPins;
            slot.buffer = nullptr;
            slot.texture = nullptr;
        }
    }

    void DeviceDescriptors::Reclaim(DescriptorSlot& slot) noexcept
    {
        ReleasePayload(slot);
        auto& pool = GetPool(slot.kind);
        --pool.retiring;
        pool.Release(slot.physicalIndex);
    }

    void DeviceDescriptors::Collect(uint64_t completed)
    {
        m_Registry.Collect(completed, [this](DescriptorSlot& slot) { Reclaim(slot); });
    }

    void DeviceDescriptors::RetainNativeUntilExit()
    {
        m_Backend->RetainNativeUntilExit();
    }

    void DeviceDescriptors::Close()
    {
        m_Registry.VisitSlots([](DescriptorSlot& slot) { ReleasePayload(slot); });
    }

    void DeviceDescriptors::RecordBindings(CommandStorage& storage,
                                           const PreparedBindings& bindings, BindPoint point)
    {
        m_Backend->RecordBindings(storage, bindings, point);
    }

#if ORIGO_DEVELOPMENT_BUILD
    DescriptorPoolStats DeviceDescriptors::GetStats(bool samplers) const
    {
        const auto& pool = samplers ? m_Samplers : m_Resources;
        const uint32_t builtins = samplers ? 2 : 0;
        return {pool.capacity,          pool.reserved, static_cast<uint32_t>(pool.free.size()),
                pool.active - builtins, pool.retiring, pool.peak - builtins,
                pool.exhaustions};
    }

    std::optional<DescriptorSnapshot> DeviceDescriptors::Inspect(bool samplers,
                                                                 uint32_t index) const
    {
        std::optional<DescriptorSnapshot> snapshot;
        m_Registry.VisitSlots(
            [&](const DescriptorSlot& slot)
            {
                if (index != 0 && slot.physicalIndex == index &&
                    samplers == (slot.kind == DescriptorKind::Sampler))
                {
                    const auto* resource = slot.Target();
                    const auto* name = slot.buffer    ? &slot.buffer->desc.debugName
                                       : slot.texture ? &slot.texture->desc.debugName
                                                      : nullptr;
                    snapshot =
                        DescriptorSnapshot{slot.kind,
                                           slot.generation,
                                           slot.debugName,
                                           name ? *name : std::string{},
                                           slot.state == ResourceState::Retiring,
                                           slot.pending,
                                           slot.lastSubmittedUse,
                                           resource && resource->state == ResourceState::Retiring,
                                           resource ? resource->descriptorPins : 0};
                }
            });
        return snapshot;
    }
#endif

    DescriptorOwner::DescriptorOwner(DeviceDescriptors& registry, DescriptorIdentity identity)
        : m_Registry(&registry), m_Identity(identity)
    {
        ++registry.m_Owner.liveChildren;
    }

    DescriptorOwner::DescriptorOwner(DescriptorOwner&& other) noexcept
        : m_Registry(std::exchange(other.m_Registry, nullptr)),
          m_Identity(std::exchange(other.m_Identity, {}))
    {
    }

    DescriptorOwner& DescriptorOwner::operator=(DescriptorOwner&& other) noexcept
    {
        if (this != &other)
        {
            Reset();
            m_Registry = std::exchange(other.m_Registry, nullptr);
            m_Identity = std::exchange(other.m_Identity, {});
        }
        return *this;
    }

    DescriptorOwner::~DescriptorOwner()
    {
        Reset();
    }

    void DescriptorOwner::Reset() noexcept
    {
        if (auto* registry = std::exchange(m_Registry, nullptr))
        {
            registry->Release(std::exchange(m_Identity, {}));
        }
    }
}
