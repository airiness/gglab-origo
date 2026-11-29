#pragma once

#include "ResourceRegistry.h"

#include <vector>

namespace origo::rhi::detail
{
    struct ResourceUse;

    struct BindingBatch
    {
        PreparedBindings prepared;
        std::vector<BoundDescriptor> native;
        std::vector<ResourceUse*> uses;
        std::vector<TextureUse> sampledTextures;
    };

    struct BindingAccess
    {
        [[nodiscard]] static std::optional<RhiError>
        Prepare(DeviceResources& resources, DeviceDescriptors& registry,
                const BindingArguments& arguments, BindingRequirements requirements,
                const char* operation, BindingBatch& batch,
                const TextureSlot* colorTarget = nullptr, const TextureSlot* depthTarget = nullptr,
                TextureSubresource colorSubresource = {}, TextureSubresource depthSubresource = {});

        // Lets ABI probes record bindings independently of production pipeline and dispatch code.
        [[nodiscard]] static std::optional<RhiError>
        RecordCompute(CommandList& list, const BindingArguments& arguments,
                      BindingRequirements requirements = {});
#if ORIGO_DEVELOPMENT_BUILD
        [[nodiscard]] static const DeviceDescriptors* GetRegistry(const Device& device);
#endif
    };
}
