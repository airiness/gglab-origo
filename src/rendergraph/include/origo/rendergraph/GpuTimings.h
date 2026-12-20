#pragma once

#include <origo/rendergraph/ExecutionObservation.h>
#include <origo/rendergraph/Graph.h>
#include <origo/rhi/Queue.h>

#include <memory>
#include <string_view>

namespace origo::rendergraph
{
    class GpuTimings;
    namespace detail
    {
        struct TimingSlot;
    }

    enum class TimingMode
    {
        Off,
        Graph,
        Selected,
        All
    };

    enum class TimingFallback
    {
        Fail,
        Graph,
        Skip
    };

    enum class TimingIssue
    {
        None,
        Unsupported,
        MissingPass,
        LimitExceeded,
        Busy,
        AllocationFailed,
        Backend,
        Stopped
    };

    struct TimingTarget
    {
        std::string_view name;
        // Zero based. Omitting the occurrence selects every pass with this name.
        std::optional<size_t> occurrence;
    };

    struct TimingDecision
    {
        TimingMode requested = TimingMode::Off;
        TimingMode actual = TimingMode::Off;
        TimingIssue issue = TimingIssue::None;
        std::optional<size_t> missingTarget;
        std::optional<rhi::TimestampSupport> unsupportedClock;
        // Set only after recording completes. Match delayed deliveries to this generation.
        rhi::TimestampRecording recording{};
    };

    struct TimingRequest
    {
        GpuTimings& pool;
        TimingMode mode;
        std::span<const TimingTarget> targets{};
        TimingFallback fallback = TimingFallback::Fail;
        // Written synchronously during preflight, including on rejection.
        TimingDecision decision{};
    };

    // One begin/end pair for the whole graph and each selected pass.
    inline constexpr uint32_t kMarkersPerInterval = 2;

    struct TimingInterval
    {
        uint32_t begin;
        uint32_t end;
    };

    struct TimedPass
    {
        PassIndex pass;
        std::string name;
        size_t occurrence;
        PassKind kind;
        TimingInterval body;
        // Includes unselected siblings, so a filtered timing still detects a changed group.
        size_t occurrenceCount = 0;
    };

    struct TimingPlan
    {
        TimingDecision decision;
        // Preserve a missed logical selection when policy permits a graph-only result.
        std::string missingName;
        std::optional<size_t> missingOccurrence;
        TimingInterval graph{};
        std::vector<TimedPass> passes;
        [[nodiscard]] uint32_t MarkerCount() const noexcept
        {
            return decision.actual == TimingMode::Off ? 0 : graph.end + 1;
        }
    };

    // The result owns its metadata and ticks, independently of the graph and page lifetime.
    struct GpuTimingResult
    {
        ExecutionKey key{};
        std::optional<rhi::SyncPoint> point;
        TimingPlan plan;
        rhi::TimestampCapabilities clock{};
        rhi::TimestampRecording recording{};
        uint64_t upperBoundNs = 0;
        std::vector<uint64_t> ticks;
        std::optional<rhi::RhiErrorKind> error;

        // Even a single interval requires validating the full sequence of markers.
        [[nodiscard]] std::variant<rhi::TimestampDelta, rhi::TimestampError>
        Measure(std::optional<PassIndex> pass = {}) const noexcept;
        // Supply one slot per planned pass in plan order. Only use the bodies on success.
        [[nodiscard]] std::variant<rhi::TimestampDelta, rhi::TimestampError>
        MeasureAll(std::span<rhi::TimestampDelta> bodies) const noexcept;
    };

    struct TimingBudget
    {
        size_t pages;
        uint32_t markersPerPage;
        uint64_t resultBytes;
        size_t pendingGroups;
    };

    // Device-thread only. Keep the pool alive through cancellation and collection, then
    // destroy it before its device. Poll never waits or submits work.
    class GpuTimings
    {
    public:
        GpuTimings(rhi::Device& device, TimingBudget budget);
        ~GpuTimings();
        GpuTimings(const GpuTimings&) = delete;
        GpuTimings& operator=(const GpuTimings&) = delete;

        // Normal shutdown drains Pending() to zero. After a timeout, Stop also permits
        // abandoning submitted samples at destruction. RHI still owns their in-flight storage.
        void Stop() noexcept { m_Stopped = true; }
        [[nodiscard]] size_t Pending() const noexcept { return m_Pending; }
        // Returns one independent result or error. Null means no delivery is ready.
        [[nodiscard]] std::unique_ptr<GpuTimingResult> Poll();

    private:
        friend class detail::Recorder;
        friend struct detail::TimingSlot;
        std::variant<detail::TimingSlot*, rhi::RhiError> Reserve(const ExecutionPlan& plan,
                                                                 TimingRequest& request);

        rhi::Device& m_Device;
        TimingBudget m_Budget;
        std::vector<std::unique_ptr<detail::TimingSlot>> m_Pages;
        size_t m_Pending = 0;
        bool m_Stopped = false;
        std::optional<rhi::RhiErrorKind> m_Fault;
    };
}
