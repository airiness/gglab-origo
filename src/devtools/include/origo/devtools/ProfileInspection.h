#pragma once

#include <origo/profiling/History.h>
#include <origo/rendergraph/Execution.h>

namespace origo::devtools
{
    enum class ProfileMode
    {
        Live,
        Hold,
        Freeze
    };

    enum class GraphRole
    {
        Scene,
        Output,
        Independent
    };

    struct ProfileGraphKey
    {
        profiling::OperationKey origin{};
        GraphRole role{};
        profiling::Submission submission{};
        bool operator==(const ProfileGraphKey&) const = default;
    };

    enum class GraphRetention
    {
        NoSubmission,
        NotRequested,
        Retained,
        Evicted,
        Busy,
        TooLarge,
        Failed,
        Invalid
    };

    struct GraphBudget
    {
        static constexpr size_t kDefaultBytes = 8 * 1024 * 1024;
        size_t graphs;
        size_t bytes;
    };

    // Both aliases share the pre-enqueue owner. Neither may own a GPU resource.
    struct GraphSource
    {
        std::shared_ptr<const rendergraph::GraphSnapshot> plan;
        std::shared_ptr<const rendergraph::GraphRunRecord> recorded;
        size_t ownerBytes =
            sizeof(rendergraph::GraphSnapshot) + sizeof(rendergraph::GraphRunRecord);
        std::shared_ptr<const std::vector<rendergraph::PlannedBarrier>> baseBarriers;
    };

    // Pointers have the same lifetime as the enclosing ProfileView. Available is
    // the admission headroom after accounting for graphs pinned by other readers.
    struct ProfileGraphView
    {
        ProfileGraphKey key;
        GraphRetention state = GraphRetention::NoSubmission;
        const rendergraph::GraphSnapshot* plan = nullptr;
        const rendergraph::GraphRunRecord* recorded = nullptr;
        size_t requiredBytes = 0;
        GraphBudget available{};
        const std::vector<rendergraph::PlannedBarrier>* baseBarriers = nullptr;
    };

    struct GraphRequest
    {
        enum class Stage
        {
            Idle,
            Pending,
            Recording,
            Finished,
            Cancelled
        };
        Stage stage = Stage::Idle;
        GraphRole role{};
        profiling::Handle handle{};
        ProfileGraphKey key{};
        GraphRetention result = GraphRetention::NotRequested;
    };

    struct ProfileView
    {
        ProfileMode mode{};
        profiling::Cursor cutoff{};
        profiling::Handle handle{};
        const profiling::Sample* sample = nullptr;
        std::span<const profiling::Entry> definitions;
        ProfileGraphView scene;
        ProfileGraphView output;
    };

    struct SelectionResult
    {
        profiling::Refusal refusal = profiling::Refusal::None;
        // Pins for Hold, bytes for Freeze.
        size_t required = 0;
        size_t available = 0;
        [[nodiscard]] bool Accepted() const noexcept { return refusal == profiling::Refusal::None; }
    };

    struct ProfileChanges
    {
        profiling::Changes page;
        profiling::Frozen rebuild;
    };

    namespace detail
    {
        struct StoredGraph;

        // The shared owner keeps storage alive after host shutdown. Pins additionally
        // synchronize the last reader with in-place reuse by the single publisher.
        class GraphPin
        {
        public:
            GraphPin() = default;
            explicit GraphPin(std::shared_ptr<StoredGraph> slot) noexcept;
            GraphPin(const GraphPin& other) noexcept;
            GraphPin(GraphPin&&) noexcept = default;
            GraphPin& operator=(GraphPin other) noexcept;
            ~GraphPin();
            explicit operator bool() const noexcept { return bool(m_Slot); }

        private:
            std::shared_ptr<StoredGraph> m_Slot;
        };
    }

    // An owned cutoff can outlive the host. Its View borrows from this copy.
    class FrozenProfile
    {
    public:
        [[nodiscard]] ProfileView View() const noexcept;

    private:
        friend class ProfileInspection;
        ProfileView m_View;
        std::shared_ptr<const profiling::Snapshot> m_Snapshot;
        detail::GraphPin m_Scene, m_Output;
    };

    // One host owns the selection and applies intents between reads. The history outlives
    // this object. Preview and Selected borrow until the next history or inspection
    // mutation. Keep a Snapshot copy for use past that boundary or on another thread.
    class ProfileInspection
    {
    public:
        ProfileInspection(profiling::History& history, GraphBudget budget);
        ProfileInspection(const ProfileInspection&) = delete;
        ProfileInspection& operator=(const ProfileInspection&) = delete;
        ~ProfileInspection();

        [[nodiscard]] const profiling::History& Records() const noexcept { return m_History; }
        // On a gap, only a successful rebuild advances next to the captured cutoff.
        [[nodiscard]] ProfileChanges Read(profiling::Cursor after,
                                          std::span<profiling::Change> changes) const;
        [[nodiscard]] ProfileView Preview(profiling::Handle handle) const noexcept;
        [[nodiscard]] ProfileView Selected() const noexcept;
        [[nodiscard]] FrozenProfile Snapshot() const noexcept { return m_Frozen; }

        // Publish once per graph, in the same writer boundary as History::Append.
        // The host validates the native queue before handing off CPU-only records.
        [[nodiscard]] GraphRetention Publish(profiling::Handle handle, ProfileGraphKey key,
                                             GraphSource source) noexcept;
        // A request affects one future operation. Publication and jumping to it are separate.
        void RequestGraph(GraphRole role) noexcept;
        void CancelGraph() noexcept;
        [[nodiscard]] std::optional<GraphRole> BeginGraph() noexcept;
        void FinishGraph(profiling::Handle handle) noexcept;
        [[nodiscard]] const GraphRequest& Request() const noexcept { return m_Request; }
        [[nodiscard]] SelectionResult Hold(profiling::Handle handle) noexcept;
        [[nodiscard]] SelectionResult Freeze();
        [[nodiscard]] SelectionResult ResumeHold() noexcept;
        void ReleaseHold() noexcept;
        void Live() noexcept;

    private:
        struct Location
        {
            ProfileGraphView view;
            size_t index = 0;
        };
        struct Publication
        {
            Location scene, output;
        };
        [[nodiscard]] Location& Locate(profiling::Handle handle, GraphRole role) noexcept;
        [[nodiscard]] ProfileGraphView Lookup(profiling::Handle handle, GraphRole role,
                                              profiling::Submission id) const noexcept;
        [[nodiscard]] detail::GraphPin Lock(profiling::Handle handle,
                                            const ProfileGraphView& graph) const noexcept;

        profiling::History& m_History;
        const GraphBudget m_Budget;
        std::vector<Publication> m_Publications;
        std::vector<std::shared_ptr<detail::StoredGraph>> m_Graphs;
        std::optional<profiling::Handle> m_Held;
        detail::GraphPin m_HeldScene, m_HeldOutput;
        FrozenProfile m_Frozen;
        GraphRequest m_Request;
        detail::GraphPin m_RequestedGraph;
    };
}
