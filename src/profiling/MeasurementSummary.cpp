#include <origo/profiling/MeasurementSummary.h>

#include <algorithm>
#include <cmath>
#include <stdexcept>

namespace origo::profiling
{
    namespace
    {
        Distribution Rank(std::vector<RankedValue>& values)
        {
            if (values.empty())
            {
                return {};
            }
            // Observe admits strictly increasing operation IDs. This secondary key gives
            // stable execution order even for equal values and for the last rank (maximum).
            std::ranges::sort(values,
                              [](const RankedValue& a, const RankedValue& b)
                              {
                                  return a.value == b.value ? a.key.operation < b.key.operation
                                                            : a.value < b.value;
                              });
            const auto count = values.size();
            // ceil(N/2) and ceil(19*N/20), without multiplying the member count.
            return {count, values[count - count / 2 - 1], values[count - count / 20 - 1],
                    values.back()};
        }
    }

    const Sample* MeasurementSummary::Find(OperationKey key) const noexcept
    {
        if (!snapshot || snapshot->cutoff.run != key.run ||
            snapshot->cutoff.generation != key.dictionary)
        {
            return nullptr;
        }
        const auto& rows = snapshot->members;
        const auto it = std::ranges::lower_bound(rows, key.operation, {},
                                                 [](const Sample& s) { return s.key.operation; });
        return it != rows.end() && it->key == key ? &*it : nullptr;
    }

    MeasurementSummary AnalyzeMeasurement(const MeasurementWindow& window)
    {
        if (!window.Report().data)
        {
            throw std::logic_error("Measurement review requires a sealed window");
        }
        MeasurementSummary result{};
        result.snapshot = window.Report().data;
        const auto& snapshot = *result.snapshot;
        result.stop = window.Reason();
        result.coverage = Summarize(snapshot, window.Plan());
        for (const auto& sample : snapshot.members)
        {
            ++result.sceneStates[sample.sceneGraph.state];
            ++result.outputStates[sample.outputGraph.state];
            ++result.workStates[sample.work.state];
        }

        std::vector<RankedValue> scratch;
        scratch.reserve(snapshot.members.size());
        const auto distribution = [&](auto read)
        {
            scratch.clear();
            for (const auto& sample : snapshot.members)
            {
                if (sample.Eligible())
                {
                    if (auto value = read(sample))
                    {
                        scratch.push_back({*value, sample.key});
                    }
                }
            }
            return Rank(scratch);
        };
        result.cpuNs = distribution(
            [](const Sample& s) -> std::optional<double>
            {
                if (s.scopeCount && s.ticksPerSecond && s.scopes[0].parent == kNoScope &&
                    s.scopes[0].complete)
                {
                    if (auto ticks = s.scopes[0].ElapsedTicks())
                    {
                        return static_cast<double>(*ticks) * 1e9 /
                               static_cast<double>(s.ticksPerSecond);
                    }
                }
                return {};
            });
        const auto time = [](const GpuRecord& graph) -> std::optional<double>
        {
            if (graph.state == Availability::Available)
            {
                if (!std::isfinite(graph.graph.nanoseconds) || graph.graph.nanoseconds < 0)
                {
                    throw std::domain_error("Invalid GPU duration in measurement");
                }
                return graph.graph.nanoseconds;
            }
            return {};
        };
        result.sceneNs = distribution([&](const Sample& s) { return time(s.sceneGraph); });
        result.outputNs = distribution([&](const Sample& s) { return time(s.outputGraph); });
        result.effectiveItems = distribution(
            [](const Sample& s) -> std::optional<double>
            {
                if (s.work.state == Availability::Available)
                {
                    return s.work.effective;
                }
                return {};
            });
        result.sceneNsPerEffectiveItem = distribution(
            [&](const Sample& s) -> std::optional<double>
            {
                const auto ns = time(s.sceneGraph);
                if (ns && s.work.state == Availability::Available && s.work.effective)
                {
                    return *ns / s.work.effective;
                }
                return {};
            });
        return result;
    }
}
