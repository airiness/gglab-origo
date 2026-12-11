#include "BindingArguments.h"
#include "BindlessLimits.h"
#include "RhiImpl.h"

#include <origo/core/CheckedArithmetic.h>

#include <algorithm>
#include <unordered_map>
#include <unordered_set>
#include <utility>

namespace origo::rhi
{
    std::optional<BindlessInfo> Device::GetBindlessInfo() const
    {
        m_Impl->CheckThread();
        if (const auto& registry = m_Impl->descriptors)
        {
            return registry->GetInfo();
        }
        return {};
    }

    std::optional<RhiError> Device::CheckBindless(const char* operation) const
    {
        m_Impl->CheckThread();
        if (m_Impl->fault)
        {
            return m_Impl->fault;
        }
        if (!m_Impl->descriptors)
        {
            return detail::UsageError(operation, "bindless is not enabled");
        }
        return {};
    }

    std::variant<uint32_t, RhiError>
    Device::ResolveBindlessIndex(DescriptorKind kind, detail::DescriptorIdentity identity) const
    {
        constexpr const char* operation = "get bindless index";
        if (auto error = CheckBindless(operation))
        {
            return std::move(*error);
        }
        if (const auto* slot = m_Impl->descriptors->Find(kind, identity))
        {
            return slot->physicalIndex;
        }
        return detail::UsageError(operation,
                                  "descriptor handle or resource is no longer live on this device");
    }

    std::variant<OwnedDescriptor<DescriptorKind::SampledTexture>, RhiError>
    Device::CreateSampledTextureView(TextureHandle texture, std::string_view debugName)
    {
        return CreateSampledTextureView(texture, 0, debugName);
    }

    std::variant<OwnedDescriptor<DescriptorKind::SampledTexture>, RhiError>
    Device::CreateSampledTextureView(TextureHandle texture, uint32_t mip,
                                     std::string_view debugName)
    {
        if (auto error = CheckBindless("create sampled texture view"))
        {
            return std::move(*error);
        }
        auto result = m_Impl->descriptors->CreateView(texture, mip, debugName);
        if (auto* error = std::get_if<RhiError>(&result))
        {
            return std::move(*error);
        }
        return OwnedDescriptor<DescriptorKind::SampledTexture>(
            std::get<detail::DescriptorOwner>(std::move(result)));
    }

    template <DescriptorKind Kind>
    std::variant<OwnedDescriptor<Kind>, RhiError>
    Device::CreateBufferView(BufferHandle buffer, BufferRange range, uint32_t strideBytes,
                             std::string_view debugName)
    {
        if (auto error = CheckBindless("create buffer view"))
        {
            return std::move(*error);
        }
        auto result = m_Impl->descriptors->CreateView(Kind, buffer, range, strideBytes, debugName);
        if (auto* error = std::get_if<RhiError>(&result))
        {
            return std::move(*error);
        }
        return OwnedDescriptor<Kind>(std::get<detail::DescriptorOwner>(std::move(result)));
    }

    std::variant<OwnedDescriptor<DescriptorKind::RawBufferSrv>, RhiError>
    Device::CreateRawBufferSrv(BufferHandle buffer, BufferRange range, std::string_view debugName)
    {
        return CreateBufferView<DescriptorKind::RawBufferSrv>(buffer, range, 0, debugName);
    }

    std::variant<OwnedDescriptor<DescriptorKind::StructuredBufferSrv>, RhiError>
    Device::CreateStructuredBufferSrv(BufferHandle buffer, BufferRange range, uint32_t strideBytes,
                                      std::string_view debugName)
    {
        return CreateBufferView<DescriptorKind::StructuredBufferSrv>(buffer, range, strideBytes,
                                                                     debugName);
    }

    std::variant<OwnedDescriptor<DescriptorKind::StructuredBufferUav>, RhiError>
    Device::CreateStructuredBufferUav(BufferHandle buffer, BufferRange range, uint32_t strideBytes,
                                      std::string_view debugName)
    {
        return CreateBufferView<DescriptorKind::StructuredBufferUav>(buffer, range, strideBytes,
                                                                     debugName);
    }

    std::variant<SamplerLease, RhiError> Device::AcquireSampler(const SamplerDesc& desc)
    {
        if (auto error = CheckBindless("acquire sampler"))
        {
            return std::move(*error);
        }
        auto result = m_Impl->descriptors->AcquireSampler(desc);
        if (auto* error = std::get_if<RhiError>(&result))
        {
            return std::move(*error);
        }
        return SamplerLease(std::get<detail::DescriptorOwner>(std::move(result)));
    }

    std::variant<SamplerHandle, RhiError> Device::GetBuiltinSampler(BuiltinSampler sampler) const
    {
        if (auto error = CheckBindless("get built-in sampler"))
        {
            return std::move(*error);
        }
        auto result = m_Impl->descriptors->GetBuiltinSampler(sampler);
        if (auto* error = std::get_if<RhiError>(&result))
        {
            return std::move(*error);
        }
        return SamplerHandle(std::get<detail::DescriptorIdentity>(result));
    }

    std::optional<RhiError> detail::BindingAccess::RecordCompute(CommandList& list,
                                                                 const BindingArguments& arguments,
                                                                 BindingRequirements requirements)
    {
        constexpr const char* operation = "record compute bindings";
        if (auto error = list.CheckRecording(operation, false))
        {
            return error;
        }
        auto& queue = *list.m_Queue->m_Impl;
        auto& owner = queue.owner;
        if (!owner.descriptors)
        {
            return UsageError(operation, "bindless is not enabled");
        }
        BindingBatch batch;
        if (auto error = Prepare(owner.resources, *owner.descriptors, arguments, requirements,
                                 operation, batch))
        {
            return error;
        }
        queue.RecordBindings(batch, BindPoint::Compute);
        return {};
    }

    std::optional<RhiError> detail::BindingAccess::Prepare(
        DeviceResources& resources, DeviceDescriptors& registry, const BindingArguments& arguments,
        BindingRequirements requirements, const char* operation, BindingBatch& batch,
        const TextureSlot* colorTarget, const TextureSlot* depthTarget,
        TextureSubresource colorSubresource, TextureSubresource depthSubresource)
    {
        if (arguments.push.size() > shader::bindless::kPushDataSizeBytes ||
            arguments.push.size() < requirements.pushSizeBytes ||
            arguments.push.size() % sizeof(uint32_t) ||
            requirements.pushSizeBytes % sizeof(uint32_t))
        {
            return UsageError(operation, "invalid push data size");
        }
        if (arguments.constants.has_value() != (requirements.passSizeBytes != 0))
        {
            return UsageError(operation, "pass constants do not match the declared block");
        }

        std::unordered_set<const DescriptorSlot*> uniqueDescriptors;
        std::unordered_map<const BufferSlot*, bool> usedBuffers;
        if (arguments.constants)
        {
            const auto& constants = *arguments.constants;
            const auto info = registry.GetInfo();
            auto* buffer = resources.buffers.Find(constants.buffer);
            if (!buffer || !core::HasAnyFlags(buffer->desc.usage, BufferUsage::ConstantBuffer) ||
                constants.sizeBytes == 0 ||
                !core::ContainsByteRange(buffer->desc.sizeBytes, constants.offsetBytes,
                                         constants.sizeBytes) ||
                constants.offsetBytes % info.constantOffsetAlignmentBytes ||
                constants.sizeBytes % kPassConstantRangeGranularityBytes ||
                constants.sizeBytes > info.maxConstantRangeBytes ||
                constants.sizeBytes < requirements.passSizeBytes)
            {
                return UsageError(operation, "invalid pass constants buffer or range");
            }
            usedBuffers.emplace(buffer, false);
            batch.uses.push_back(buffer);
            batch.prepared.constants =
                BoundConstants{buffer->backend.get(), {constants.offsetBytes, constants.sizeBytes}};
        }
        for (const auto& handle : arguments.descriptors)
        {
            auto* slot = std::visit([&registry]<DescriptorKind Kind>(DescriptorHandle<Kind> value)
                                    { return registry.Find(Kind, value.m_Identity); }, handle);
            if (!slot)
            {
                return UsageError(operation,
                                  "descriptor handle or resource is no longer live on this device");
            }
            if (!uniqueDescriptors.insert(slot).second)
            {
                continue;
            }
            const TextureSubresource sampledSubresource{slot->mip, 0};
            if (colorTarget &&
                ((slot->texture == colorTarget && sampledSubresource == colorSubresource) ||
                 (depthTarget && slot->texture == depthTarget &&
                  sampledSubresource == depthSubresource) ||
                 slot->kind == DescriptorKind::StructuredBufferUav))
            {
                return UsageError(operation,
                                  "graphics bindings cannot use the active attachment or a UAV");
            }
            if (slot->texture && slot->texture->PendingLayout(sampledSubresource) &&
                slot->texture->PendingLayout(sampledSubresource) != ImageLayout::ShaderReadOnly)
            {
                return UsageError(operation,
                                  "sampled texture has a different layout in this batch");
            }
            if (slot->buffer)
            {
                const bool uav = slot->kind == DescriptorKind::StructuredBufferUav;
                const auto [entry, inserted] = usedBuffers.emplace(slot->buffer, uav);
                if (!inserted && (uav || entry->second))
                {
                    return UsageError(operation,
                                      "a UAV buffer cannot also be used by another binding");
                }
            }
            batch.uses.push_back(slot);
            if (auto* target = slot->Target())
            {
                batch.uses.push_back(target);
            }
            if (slot->texture)
            {
                batch.sampledTextures.push_back({slot->texture, sampledSubresource});
            }
            batch.native.push_back({slot->kind, slot->physicalIndex});
        }

        std::ranges::copy(arguments.push, batch.prepared.push.begin());
        return {};
    }

#if ORIGO_DEVELOPMENT_BUILD
    const detail::DeviceDescriptors* detail::BindingAccess::GetRegistry(const Device& device)
    {
        device.m_Impl->CheckThread();
        const auto& descriptors = device.m_Impl->descriptors;
        return descriptors ? &*descriptors : nullptr;
    }
#endif
}
