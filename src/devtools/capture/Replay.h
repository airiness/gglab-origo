#pragma once

#include <filesystem>
#include <optional>
#include <string>

namespace origo::capture::detail
{
    struct RecipeCheck
    {
        bool accepted;
        std::string report;
    };

    [[nodiscard]] std::string ListReplayCases();
    [[nodiscard]] RecipeCheck
    CheckReplayRecipe(const std::filesystem::path& recipe, const std::filesystem::path& input,
                      const std::optional<std::filesystem::path>& environment);
}
