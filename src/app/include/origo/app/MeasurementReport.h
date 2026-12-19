#pragma once

#include <origo/profiling/MeasurementWindow.h>

#include <filesystem>
#include <nlohmann/json_fwd.hpp>
#include <string_view>

namespace origo::app
{
    struct MeasurementSource
    {
        std::string_view host;
        std::string_view mode;
        const nlohmann::json& device;
        const nlohmann::json& workload;
        size_t budgetBytes;
        std::optional<uint32_t> deadlineMs;
    };

    // Writes a sealed report, including partial results. Returns the measurement verdict.
    // Opening, writing or publishing the file can throw independently of that verdict.
    [[nodiscard]] bool WriteMeasurementReport(const std::filesystem::path& path,
                                              const profiling::MeasurementWindow& window,
                                              const MeasurementSource& source);
}
