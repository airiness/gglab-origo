#pragma once

#include <origo/rhi/Bindless.h>
#include <origo/rhi/ResourceHandle.h>

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <variant>

namespace origo::rhi
{
    using DescriptorReference =
        std::variant<DescriptorHandle<DescriptorKind::SampledTexture>,
                     DescriptorHandle<DescriptorKind::RawBufferSrv>,
                     DescriptorHandle<DescriptorKind::StructuredBufferSrv>,
                     DescriptorHandle<DescriptorKind::StructuredBufferUav>, SamplerHandle>;

    struct PassConstants
    {
        BufferHandle buffer;
        uint64_t offsetBytes = 0;
        uint64_t sizeBytes = 0;
    };

    struct BindingArguments
    {
        std::optional<PassConstants> constants;
        std::span<const std::byte> push;
        // Include every descriptor the shader can reach. Keep both spans valid until return.
        std::span<const DescriptorReference> descriptors;
    };
}
