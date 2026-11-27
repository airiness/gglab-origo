#pragma once

#include <origo/shader/ShaderContainer.h>

#include <slang.h>

#include <optional>
#include <string>
#include <vector>

namespace origo::shaderc
{
    struct BindlessBlock
    {
        std::string sharedType;
        std::uint32_t sizeBytes;

        bool operator==(const BindlessBlock&) const = default;
    };

    struct BindlessBlocks
    {
        std::optional<BindlessBlock> pass;
        std::optional<BindlessBlock> push;

        bool operator==(const BindlessBlocks&) const = default;
    };

    [[nodiscard]] std::vector<BindlessBlocks> ValidateBindlessLayout(slang::ProgramLayout& layout,
                                                                     shader::TargetProfile profile);
}
