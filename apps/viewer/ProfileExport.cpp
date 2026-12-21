#include "ProfileExport.h"
#include "ViewerDiagnostics.h"
#include "ViewerProfile.h"

#include <origo/app/MeasurementReport.h>
#include <origo/core/Require.h>

#include <chrono>

namespace origo::viewer
{
    void ExportProfile(const profiling::MeasurementWindow& window, const BenchmarkOptions& options,
                       const nlohmann::json& device, const nlohmann::json& workload)
    {
        using Clock = std::chrono::steady_clock;
        const auto start = Clock::now();
        const bool success = app::WriteMeasurementReport(
            options.report, window,
            {"viewer", options.mode, device, workload,
             options.budgetBytes.value_or(ViewerProfile::kDefaultBudget), options.deadlineMs});
        const auto ns =
            std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now() - start).count();
        Emit({{"event", "measurement-export"},
              {"exportNs", ns},
              {"success", success},
              {"members", window.Size()}});
        core::Require(success, "Measurement incomplete or failed validation");
    }
}
