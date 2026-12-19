#pragma once

#include "OffscreenCheck.h"
#include <origo/profiling/MeasurementWindow.h>

namespace origo::viewer
{
    void ExportProfile(const profiling::MeasurementWindow& window, const BenchmarkOptions& options,
                       const nlohmann::json& device, const nlohmann::json& workload);
}
