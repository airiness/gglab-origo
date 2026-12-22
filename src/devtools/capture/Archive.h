#pragma once

#include <origo/capture/Package.h>

#include <nlohmann/json.hpp>

#include <array>
#include <stdexcept>
#include <string_view>

namespace origo::capture::detail
{
    using Json = nlohmann::json;
    using Digest = std::array<unsigned char, 32>;

    inline void Check(bool ok, const std::string& reason)
    {
        if (!ok)
        {
            throw std::runtime_error(reason);
        }
    }

    [[nodiscard]] Digest ComputeDigest(std::string_view bytes);
    [[nodiscard]] std::string Sha256(std::string_view bytes);
    [[nodiscard]] Json Parse(std::string_view bytes);
    [[nodiscard]] std::string ReadFileBytes(const std::filesystem::path& path);
    [[nodiscard]] std::vector<Artifact> LoadClear(const std::filesystem::path& source,
                                                  const std::filesystem::path& recipe);
    [[nodiscard]] Json DescribeClear(Package& package);
}
