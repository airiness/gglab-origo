#pragma once

#include <origo/rhi/Bindless.h>

#include <array>
#include <string_view>

namespace origo::rhi::detail
{
    inline constexpr uint64_t kPassConstantOffsetAlignmentBytes = 256;
    inline constexpr uint64_t kPassConstantRangeGranularityBytes = 256;
    inline constexpr uint64_t kRawViewOffsetAlignmentBytes = 16;
    inline constexpr uint32_t kMaxStructuredViewStrideBytes = 2048;

    struct BuiltinSamplerEntry
    {
        BuiltinSampler sampler;
        SamplerDesc desc;
        std::string_view name;
    };

    // Order determines the physical slots allocated after the null slot.
    inline constexpr std::array kBuiltinSamplers{
        BuiltinSamplerEntry{BuiltinSampler::PointClamp,
                            {.filter = SamplerFilter::Point,
                             .addressU = SamplerAddress::Clamp,
                             .addressV = SamplerAddress::Clamp},
                            "PointClamp"},
        BuiltinSamplerEntry{BuiltinSampler::LinearClamp,
                            {.filter = SamplerFilter::Linear,
                             .addressU = SamplerAddress::Clamp,
                             .addressV = SamplerAddress::Clamp},
                            "LinearClamp"},
    };

    inline constexpr uint32_t kNullDescriptorSlot = 0;
    inline constexpr uint32_t kReservedResourceSlots = BindlessInfo::kReservedResourceSlots;
    static_assert(kReservedResourceSlots == kNullDescriptorSlot + 1);
    inline constexpr uint32_t kReservedSamplerSlots =
        kReservedResourceSlots + static_cast<uint32_t>(kBuiltinSamplers.size());
    inline constexpr uint32_t kMinResourceCapacity = kReservedResourceSlots + 1;
    inline constexpr uint32_t kMinSamplerCapacity = kReservedSamplerSlots;
}
