#include "ProfilerDetails.h"

#include <origo/rhi/Timestamp.h>

#include <algorithm>
#include <format>

namespace origo::devtools::detail
{
    namespace p = profiling;

    CpuBreakdown AnalyzeCpu(const p::Sample& sample)
    {
        CpuBreakdown result;
        if (sample.scopeCount > sample.scopes.size())
        {
            result.validTree = false;
            return result;
        }
        std::array<uint64_t, p::kMaxScopes> lastEnd{}, children{};
        result.validTree = !sample.diagnostics.invalidNesting;
        for (size_t i = 0; i < sample.scopeCount; ++i)
        {
            const auto& scope = sample.scopes[i];
            auto& row = result.rows[i];
            row.elapsed = scope.ElapsedTicks();
            if (!row.elapsed)
            {
                result.validTree = false;
                continue;
            }
            result.begin = std::min(result.begin, scope.begin);
            result.end = std::max(result.end, scope.end);
            const auto parent = scope.parent;
            if (parent == p::kNoScope)
            {
                continue;
            }
            if (parent >= i || scope.begin < sample.scopes[parent].begin ||
                scope.end > sample.scopes[parent].end || scope.begin < lastEnd[parent])
            {
                result.validTree = false;
                continue;
            }
            result.rows[parent].hasChildren = true;
            children[parent] += *row.elapsed;
            lastEnd[parent] = scope.end;
        }
        if (result.validTree)
        {
            for (size_t i = 0; i < sample.scopeCount; ++i)
            {
                const auto& scope = sample.scopes[i];
                // A missing child invalidates the decomposition, not the measured parent span.
                if (scope.childTicks == children[i])
                {
                    result.rows[i].self = scope.SelfTicks();
                }
            }
        }
        return result;
    }

    std::optional<QueueBreakdown> AnalyzeQueue(const p::GpuRecord& gpu, bool byDuration)
    {
        if (gpu.state != p::Availability::Available || gpu.count > gpu.passes.size() ||
            gpu.stage == p::TimestampStage::Unknown)
        {
            return {};
        }
        using Stage = rhi::TimestampStage;
        const rhi::TimestampCapabilities clock{
            gpu.stage == p::TimestampStage::EndOfPipe ? Stage::EndOfPipe : Stage::AllCommands,
            gpu.validBits, gpu.nanosecondsPerTick, gpu.ticksPerSecond, gpu.domain};
        const rhi::TimestampRecording source{gpu.domain, gpu.page, gpu.generation,
                                             static_cast<uint32_t>(2 + 2 * gpu.count)};
        const auto offset = [&](uint64_t tick, uint32_t index) -> std::optional<uint64_t>
        {
            const auto delta = rhi::MeasureTimestamps(clock, {source, 0, gpu.graph.begin},
                                                      {source, index, tick}, gpu.upperBoundNs);
            if (const auto* measured = std::get_if<rhi::TimestampDelta>(&delta))
            {
                return measured->ticks;
            }
            return {};
        };
        const auto total = offset(gpu.graph.end, source.count - 1);
        if (!total)
        {
            return {};
        }
        QueueBreakdown result;
        result.ticks = result.uncovered = *total;
        uint64_t previous = 0;
        for (size_t i = 0; i < gpu.count; ++i)
        {
            const auto& interval = gpu.passes[i].body;
            const auto start = offset(interval.begin, static_cast<uint32_t>(2 * i + 1));
            const auto end = offset(interval.end, static_cast<uint32_t>(2 * i + 2));
            if (!start || !end || *start < previous || *start > *end || *end > *total)
            {
                return {};
            }
            result.bodies[i] = {i, *start, *end - *start};
            result.uncovered -= *end - *start;
            previous = *end;
        }
        if (byDuration)
        {
            using Body = QueueBreakdown::Body;
            std::ranges::sort(
                std::span(result.bodies).first(gpu.count), [](const Body& a, const Body& b)
                { return a.ticks == b.ticks ? a.ordinal < b.ordinal : a.ticks > b.ticks; });
        }
        return result;
    }

    std::string FormatCounter(const p::CounterValue* value)
    {
        if (!value)
        {
            return "Missing";
        }
        return std::visit(
            [](auto v) -> std::string
            {
                if constexpr (std::is_same_v<decltype(v), p::Unavailable>)
                {
                    return v == p::Unavailable::Overflow ? "Overflow" : "Missing";
                }
                else
                {
                    return std::format("{}", v);
                }
            },
            *value);
    }

    const char* Name(p::Availability state)
    {
        using enum p::Availability;
        switch (state)
        {
        case NotSelected:
            return "NotSelected";
        case NotBuilt:
            return "NotBuilt";
        case Unsupported:
            return "Unsupported";
        case Rejected:
            return "Rejected";
        case BudgetFull:
            return "BudgetFull";
        case Pending:
            return "Pending";
        case Available:
            return "Available";
        case ReadFailed:
            return "ReadFailed";
        case InvalidIdentity:
            return "InvalidIdentity";
        case FailedValidation:
            return "FailedValidation";
        case TimedOut:
            return "TimedOut";
        case Cancelled:
            return "Cancelled";
        }
        return "Unknown";
    }
}
