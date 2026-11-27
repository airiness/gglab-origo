#pragma once

#include <origo/shader/ShaderContainer.h>

#include <slang.h>

#include <set>
#include <string>
#include <string_view>
#include <vector>

namespace origo::shaderc
{
    // Run after entry specialization, while records still have their source type identities.
    inline constexpr char kBindlessResourcePass[] = "lowerDynamicResourceHeap";

    using BindlessRecordTypes = std::set<std::string, std::less<>>;

    [[nodiscard]] BindlessRecordTypes GetBindlessRecordTypes(slang::ProgramLayout& layout,
                                                             const std::vector<std::string>& names);

    struct BindlessCodegenDiagnostics
    {
        std::string_view ir;
        std::string_view before;
        std::string_view after;
    };

    [[nodiscard]] BindlessCodegenDiagnostics SplitBindlessDiagnostics(std::string_view diagnostics);

    // Returns whether the inspected entry contains a typed heap access.
    [[nodiscard]] bool ValidateBindlessResources(std::string_view ir, const shader::ShaderKey& key,
                                                 const BindlessRecordTypes& records);
}
