#pragma once

#include <cstdint>
#include <optional>

namespace origo::capture
{
    // The host verifies native ownership before projecting a single graphics queue per Run.
    struct GraphId
    {
        uint64_t run, operation, graph, submission, point;
        bool operator==(const GraphId&) const = default;
    };

    struct Publication
    {
        uint64_t scene, sequence, revision;
        bool operator==(const Publication&) const = default;
    };

    struct TimingSource
    {
        uint64_t domain, page, generation;
        uint32_t markers;
        bool operator==(const TimingSource&) const = default;
    };

    enum class Delivery
    {
        NotSelected,
        BudgetFull,
        Pending,
        Available,
        Failed
    };

    struct SubmittedGraph
    {
        GraphId id;
        TimingSource source{};
        Delivery timing = source.markers ? Delivery::Pending : Delivery::NotSelected;
        std::optional<double> nanoseconds{};
        bool operator==(const SubmittedGraph&) const = default;
    };

    enum class Presentation
    {
        None,
        Offscreen,
        Pending,
        Presented,
        Suboptimal,
        OutOfDate,
        Failed
    };

    struct WorkCounts
    {
        uint32_t requested, effective;
        bool operator==(const WorkCounts&) const = default;
    };

    enum class AcquireSkip
    {
        None,
        NotReady,
        Timeout,
        OutOfDate
    };

    // A single operation. No history slot, graph, image or readback is retained.
    struct Submission
    {
        SubmittedGraph primary;
        uint64_t colorRevision;
        std::optional<Publication> publication{};
        Delivery work = Delivery::NotSelected;
        std::optional<WorkCounts> counts{};
        std::optional<SubmittedGraph> output{};
        Presentation presentation = Presentation::None;
        AcquireSkip skipped = AcquireSkip::None;
        bool operator==(const Submission&) const = default;

        [[nodiscard]] bool BindOutput(SubmittedGraph graph, uint64_t producerPoint,
                                      uint64_t importedColor, bool window) noexcept;
        [[nodiscard]] bool Present(GraphId id, Presentation result) noexcept;
        [[nodiscard]] bool DeliverWork(Publication origin, uint64_t point,
                                       std::optional<WorkCounts> value) noexcept;
        [[nodiscard]] bool DeliverTiming(GraphId id, TimingSource source,
                                         std::optional<double> nanoseconds) noexcept;
        [[nodiscard]] bool Pending() const noexcept;
    };
}
