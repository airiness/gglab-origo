#pragma once

#include <origo/profiling/MeasurementWindow.h>

#include <map>

namespace origo::profiling
{
    // Locate the member in the frozen snapshot, even after live history has evicted it.
    struct RankedValue
    {
        double value;
        OperationKey key;
    };

    struct Distribution
    {
        size_t count = 0;
        std::optional<RankedValue> p50, p95, maximum;
    };

    struct MeasurementSummary
    {
        // Share the sealed copy and its original budget charge. Lookup never reads live history.
        std::shared_ptr<const Snapshot> snapshot;
        StopReason stop = StopReason::Stopped;
        Coverage coverage;
        // Count every recorded state before excluding invalid members from distributions.
        std::map<Availability, size_t> sceneStates, outputStates, workStates;
        Distribution cpuNs, sceneNs, outputNs, effectiveItems, sceneNsPerEffectiveItem;

        [[nodiscard]] const Sample* Find(OperationKey key) const noexcept;

        [[nodiscard]] bool Success() const noexcept
        {
            return stop == StopReason::Complete && coverage.complete && coverage.businessValid;
        }
    };

    // Review only. Uses scratch storage proportional to the frozen member count.
    [[nodiscard]] MeasurementSummary AnalyzeMeasurement(const MeasurementWindow& window);
}
