#pragma once

#include <origo/core/Bytes.h>
#include <origo/rhi/Device.h>

#include <array>
#include <cstdint>
#include <optional>
#include <span>

namespace origo::render::detail
{
    // The first word can be patched with a graph binding. Only the program owner
    // knows the layout of the remaining constants.
    struct WorkBindings
    {
        uint32_t data = 0;
        std::array<std::byte, 12> constants{};
    };

    struct WorkKernel
    {
        rhi::ComputePipelineHandle pipeline;
        std::optional<WorkBindings> bindings{};
    };

    template <typename Indices> struct WorkPush
    {
        Indices indices;
        WorkBindings bindings{};

        [[nodiscard]] std::span<const std::byte> Bytes(const WorkKernel& kernel)
        {
            if (!kernel.bindings)
            {
                return core::Bytes(indices);
            }
            bindings = *kernel.bindings;
            return core::Bytes(*this);
        }
    };
}
