#pragma once

#include "Backend.h"

namespace origo::rhi::detail
{
    using DescriptorReference =
        std::variant<DescriptorHandle<DescriptorKind::SampledTexture>,
                     DescriptorHandle<DescriptorKind::RawBufferSrv>,
                     DescriptorHandle<DescriptorKind::StructuredBufferSrv>,
                     DescriptorHandle<DescriptorKind::StructuredBufferUav>, SamplerHandle>;

    struct PassConstants
    {
        BufferHandle buffer;
        uint64_t offsetBytes;
        uint64_t sizeBytes;
    };

    // The caller supplies every descriptor that the command can reach through its inputs.
    struct BindingArguments
    {
        std::optional<PassConstants> constants;
        std::span<const std::byte> push;
        std::span<const DescriptorReference> descriptors;
    };

    struct BindingRequirements
    {
        uint64_t passSizeBytes = 0;
        size_t pushSizeBytes = 0;
    };

    struct BindingAccess
    {
        [[nodiscard]] static std::optional<RhiError>
        RecordCompute(CommandList& list, const BindingArguments& arguments,
                      BindingRequirements requirements = {});
#if ORIGO_DEVELOPMENT_BUILD
        [[nodiscard]] static const DeviceDescriptors* GetRegistry(const Device& device);
#endif
    };
}
