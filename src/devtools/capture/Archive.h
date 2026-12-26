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

    // Material map limits of the Viewer scenes in measurement and replay records.
    inline constexpr unsigned kCourtyardMaps = 25;
    inline constexpr unsigned kRasterFixtureMaps = 4;

    inline constexpr char kClearRecipeDigest[] =
        "7fcac506865a7daa64e445ae8dcd7c2ae48b7c75b971dcb2ed6997de0ad9fb2e";

    enum class FileRole
    {
        Entry,
        Metadata,
        ClearData,
        Measurement
    };

    inline void Check(bool ok, std::string_view reason)
    {
        if (!ok)
        {
            throw std::runtime_error(std::string(reason));
        }
    }

    [[nodiscard]] Digest ComputeDigest(std::string_view bytes);
    [[nodiscard]] std::string Sha256(std::string_view bytes);
    [[nodiscard]] Json Parse(std::string_view bytes);
    [[nodiscard]] std::string ReadFileBytes(const std::filesystem::path& path, FileRole role);
    [[nodiscard]] std::vector<Artifact> LoadClear(const std::filesystem::path& source,
                                                  const std::filesystem::path& recipe);
    [[nodiscard]] Json DescribeClear(Package& package);
    [[nodiscard]] std::vector<Artifact> LoadMeasurement(const std::filesystem::path& source);
    [[nodiscard]] Json DescribeMeasurement(Package& package);
    [[nodiscard]] std::vector<Artifact> LoadDetailed(const std::filesystem::path& source);
    [[nodiscard]] Json DescribeDetailed(Package& package);
    [[nodiscard]] Artifact EncodeSnapshot(const ExecutionSnapshot& snapshot);
    [[nodiscard]] Artifact LoadSnapshot(const std::filesystem::path& source, bool scene);
    [[nodiscard]] Json EncodeScene(SceneEvidence scene);
    [[nodiscard]] SceneEvidence DecodeScene(Json node);
    void ValidateScene(const SceneEvidence& scene, const ExecutionSnapshot& snapshot);
    [[nodiscard]] Json DescribeSnapshot(Package& package);
}
