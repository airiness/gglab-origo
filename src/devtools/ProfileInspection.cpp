#include <origo/devtools/ProfileInspection.h>

#include <algorithm>
#include <atomic>

namespace origo::devtools
{
    namespace p = profiling;
    namespace rg = rendergraph;

    struct detail::StoredGraph
    {
        ProfileGraphKey key;
        GraphSource source;
        size_t bytes = 0;
        std::atomic<size_t> readers{0};

        bool Pinned() const noexcept { return readers.load(std::memory_order_acquire) != 0; }
    };

    detail::GraphPin::GraphPin(std::shared_ptr<StoredGraph> slot) noexcept : m_Slot(std::move(slot))
    {
        if (m_Slot)
        {
            m_Slot->readers.fetch_add(1, std::memory_order_relaxed);
        }
    }

    detail::GraphPin::GraphPin(const GraphPin& other) noexcept : GraphPin(other.m_Slot)
    {
    }

    detail::GraphPin& detail::GraphPin::operator=(GraphPin other) noexcept
    {
        m_Slot.swap(other.m_Slot);
        return *this;
    }

    detail::GraphPin::~GraphPin()
    {
        if (m_Slot)
        {
            // Only the host can acquire the first pin. Reader copies always start
            // from an existing pin, so zero stays stable until the next host lock.
            m_Slot->readers.fetch_sub(1, std::memory_order_release);
        }
    }

    namespace
    {
        // Charge backing capacity, including nested ranges, command accesses and capture
        // lists. Charge even inline string capacity conservatively. No allocation here.
        class Footprint
        {
        public:
            void Add(size_t count, size_t stride = 1) noexcept
            {
                bytes = count > (SIZE_MAX - bytes) / stride ? SIZE_MAX : bytes + count * stride;
            }

            template <typename T> void Array(const std::vector<T>& items) noexcept
            {
                Add(items.capacity(), sizeof(T));
            }

            void Accesses(const std::vector<rg::PlannedAccess>& accesses) noexcept
            {
                Array(accesses);
                for (const auto& access : accesses)
                {
                    Array(access.ranges);
                    Array(access.sources);
                }
            }

            void History(const rg::GpuAccessHistory& history) noexcept
            {
                Array(history.visible);
                Array(history.readers);
            }

            void Barriers(const std::vector<rg::PlannedBarrier>& barriers) noexcept
            {
                Array(barriers);
                for (const auto& barrier : barriers)
                {
                    Array(barrier.hazards);
                }
            }

            size_t bytes = 0;
        };

        size_t RetainedBytes(const GraphSource& source) noexcept
        {
            Footprint total;
            const auto& plan = *source.plan;
            const auto& run = *source.recorded;
            total.Add(sizeof(detail::StoredGraph));
            total.Add(std::max(source.ownerBytes, sizeof(plan) + sizeof(run)));
            total.Array(plan.resources);
            for (const auto& resource : plan.resources)
            {
                total.Add(resource.name.capacity() + 1);
                total.Array(resource.initial.ranges);
                for (const auto& range : resource.initial.ranges)
                {
                    if (range.gpu)
                    {
                        total.History(*range.gpu);
                    }
                }
            }
            total.Array(plan.passes);
            for (const auto& pass : plan.passes)
            {
                total.Add(pass.name.capacity() + 1);
                total.Accesses(pass.accesses);
                total.Array(pass.publishedSets);
            }
            total.Accesses(plan.exports);
            total.Array(plan.finalContents);
            for (const auto& contents : plan.finalContents)
            {
                total.Array(contents);
            }
            total.Array(plan.lifetimes);
            const auto& sync = plan.synchronization;
            total.Array(sync.hazards);
            total.Barriers(sync.barriers);
            if (source.baseBarriers && source.baseBarriers.get() != &sync.barriers)
            {
                total.Barriers(*source.baseBarriers);
            }
            total.Array(sync.finalAccess);
            for (const auto& ranges : sync.finalAccess)
            {
                total.Array(ranges);
                for (const auto& range : ranges)
                {
                    total.History(range.gpu);
                }
            }
            total.Array(sync.observations);
            for (const auto& observation : sync.observations)
            {
                total.Barriers(observation.beforeCopy);
                total.Barriers(observation.afterCopy);
            }
            total.Array(run.passes);
            total.Array(run.allocations);
            for (const auto& allocation : run.allocations)
            {
                total.Add(allocation.name.capacity() + 1);
            }
            total.Array(run.barriers);
            for (const auto& barrier : run.barriers)
            {
                total.Array(barrier.barrier.hazards);
            }
            total.Array(run.captures);
            for (const auto& capture : run.captures)
            {
                total.Array(capture.capture.contents);
                total.Array(capture.capture.requests);
            }
            total.Array(run.commands);
            for (const auto& command : run.commands)
            {
                total.Add(command.name.capacity() + 1);
                total.Array(command.accesses);
            }
            total.Array(run.shaderInputs);
            for (const auto& inputs : run.shaderInputs)
            {
                total.Array(inputs.fields);
                for (const auto& field : inputs.fields)
                {
                    total.Add(field.name.capacity() + 1);
                }
            }
            return total.bytes;
        }

        GraphRole PrimaryRole(const p::Sample& sample) noexcept
        {
            return sample.scene ? GraphRole::Scene : GraphRole::Independent;
        }
    }

    ProfileInspection::ProfileInspection(p::History& history, GraphBudget budget)
        : m_History(history), m_Budget(budget), m_Publications(history.SlotCount()),
          m_Graphs(budget.graphs)
    {
        // Allocate handoff storage before any submission. Reader pins may outlive the host.
        for (auto& slot : m_Graphs)
        {
            slot = std::make_shared<detail::StoredGraph>();
        }
    }

    ProfileInspection::~ProfileInspection()
    {
        CancelGraph();
        Live();
    }

    void ProfileInspection::CancelGraph() noexcept
    {
        if (m_RequestedGraph)
        {
            m_History.Release(m_Request.handle);
            m_RequestedGraph = {};
        }
        m_Request.stage = GraphRequest::Stage::Cancelled;
    }

    void ProfileInspection::RequestGraph(GraphRole role) noexcept
    {
        if (m_Request.stage != GraphRequest::Stage::Recording)
        {
            CancelGraph();
            m_Request = {GraphRequest::Stage::Pending, role};
        }
    }

    std::optional<GraphRole> ProfileInspection::BeginGraph() noexcept
    {
        if (m_Request.stage != GraphRequest::Stage::Pending)
        {
            return {};
        }
        // Only the host thread can acquire a new reader during this operation.
        // The exact nested payload is checked in Publish before replacing any graph.
        auto available = m_Budget;
        for (const auto& slot : m_Graphs)
        {
            if (slot->Pinned())
            {
                --available.graphs;
                available.bytes -= slot->bytes;
            }
        }
        constexpr auto minimum =
            sizeof(detail::StoredGraph) + sizeof(rg::GraphSnapshot) + sizeof(rg::GraphRunRecord);
        if (!available.graphs || available.bytes < minimum || !m_History.PinsAvailable())
        {
            m_Request.stage = GraphRequest::Stage::Finished;
            m_Request.result =
                m_Budget.bytes < minimum ? GraphRetention::TooLarge : GraphRetention::Busy;
            return {};
        }
        m_Request.stage = GraphRequest::Stage::Recording;
        return m_Request.role;
    }

    void ProfileInspection::FinishGraph(p::Handle handle) noexcept
    {
        if (m_Request.stage != GraphRequest::Stage::Recording)
        {
            return;
        }
        const auto view = Preview(handle);
        const auto& graph = m_Request.role == GraphRole::Output ? view.output : view.scene;
        if (view.sample && m_Request.role == GraphRole::Output &&
            view.sample->acquireSkip != p::AcquireSkip::None)
        {
            // Acquisition skipped the entire output attempt.
            m_Request.stage = GraphRequest::Stage::Pending;
            return;
        }
        m_Request.stage = GraphRequest::Stage::Finished;
        m_Request.handle = handle;
        m_Request.key = graph.key;
        m_Request.result = !view.sample || graph.key.role != m_Request.role ||
                                   graph.state == GraphRetention::NotRequested
                               ? GraphRetention::Failed
                               : graph.state;
        if (m_Request.result == GraphRetention::Retained)
        {
            if (m_History.Hold(handle))
            {
                m_RequestedGraph = Lock(handle, graph);
            }
            else
            {
                m_Request.result = GraphRetention::Busy;
            }
        }
    }

    ProfileChanges ProfileInspection::Read(p::Cursor after, std::span<p::Change> changes) const
    {
        ProfileChanges result{m_History.Read(after, changes), {}};
        if (result.page.gap)
        {
            result.rebuild = m_History.Rebuild();
            if (result.rebuild.data)
            {
                result.page.next = result.rebuild.data->cutoff;
            }
        }
        return result;
    }

    ProfileInspection::Location& ProfileInspection::Locate(p::Handle handle,
                                                           GraphRole role) noexcept
    {
        auto& entry = m_Publications[handle.slot];
        return role == GraphRole::Output ? entry.output : entry.scene;
    }

    GraphRetention ProfileInspection::Publish(p::Handle handle, ProfileGraphKey key,
                                              GraphSource source) noexcept
    {
        using State = GraphRetention;
        const auto* sample = m_History.Find(handle);
        if (!sample || key.origin != handle.key || !key.submission.point || !key.submission.graph ||
            !key.submission.submission ||
            (key.role != GraphRole::Output && key.role != PrimaryRole(*sample)) ||
            key.submission !=
                (key.role == GraphRole::Output ? sample->outputGraph.id : sample->sceneGraph.id))
        {
            return State::Invalid;
        }
        auto& location = Locate(handle, key.role);
        if (location.view.key == key ||
            (source.baseBarriers && (source.baseBarriers.owner_before(source.plan) ||
                                     source.plan.owner_before(source.baseBarriers))) ||
            (source.plan && source.recorded &&
             (source.plan.owner_before(source.recorded) ||
              source.recorded.owner_before(source.plan))) ||
            (source.recorded && (!source.recorded->point ||
                                 source.recorded->point->GetValue() != key.submission.point)))
        {
            return State::Invalid;
        }
        location = {};
        auto& view = location.view;
        view.key = key;
        if (!source.plan || !source.recorded)
        {
            return view.state = State::Failed;
        }
        view.requiredBytes = RetainedBytes(source);
        view.available = m_Budget;
        size_t used = 0;
        size_t candidate = m_Graphs.size();
        for (size_t i = 0; i < m_Graphs.size(); ++i)
        {
            const auto& slot = m_Graphs[i];
            used += slot->bytes;
            if (slot->Pinned())
            {
                --view.available.graphs;
                view.available.bytes -= slot->bytes;
            }
            else if (candidate == m_Graphs.size() ||
                     slot->key.origin.operation < m_Graphs[candidate]->key.origin.operation)
            {
                candidate = i;
            }
        }
        if (view.requiredBytes == SIZE_MAX || view.requiredBytes > m_Budget.bytes)
        {
            return view.state = State::TooLarge;
        }
        if (!view.available.graphs || view.requiredBytes > view.available.bytes)
        {
            return view.state = State::Busy;
        }
        // Do not displace any record until both limits admit the incoming graph.
        used -= m_Graphs[candidate]->bytes;
        while (used > m_Budget.bytes - view.requiredBytes)
        {
            // Slot order no longer reflects age after the first turnover.
            detail::StoredGraph* oldest = nullptr;
            for (const auto& slot : m_Graphs)
            {
                if (slot != m_Graphs[candidate] && slot->bytes && !slot->Pinned() &&
                    (!oldest || slot->key.origin.operation < oldest->key.origin.operation))
                {
                    oldest = slot.get();
                }
            }
            // Admission already excluded all pinned bytes. Readers can only leave.
            used -= oldest->bytes;
            oldest->source = {};
            oldest->key = {};
            oldest->bytes = 0;
        }
        location.index = candidate;
        auto& destination = *m_Graphs[candidate];
        destination.key = key;
        destination.source = std::move(source);
        destination.bytes = view.requiredBytes;
        return view.state = State::Retained;
    }

    ProfileGraphView ProfileInspection::Lookup(p::Handle handle, GraphRole role,
                                               p::Submission id) const noexcept
    {
        const ProfileGraphKey key{handle.key, role, id};
        const auto& entry = m_Publications[handle.slot];
        const auto& location = role == GraphRole::Output ? entry.output : entry.scene;
        auto view = location.view;
        if (view.key != key)
        {
            return {key, id.point ? GraphRetention::NotRequested : GraphRetention::NoSubmission};
        }
        if (view.state == GraphRetention::Retained)
        {
            const auto& slot = *m_Graphs[location.index];
            if (slot.key != key)
            {
                view.state = GraphRetention::Evicted;
            }
            else
            {
                view.plan = slot.source.plan.get();
                view.recorded = slot.source.recorded.get();
                view.baseBarriers = slot.source.baseBarriers.get();
            }
        }
        return view;
    }

    detail::GraphPin ProfileInspection::Lock(p::Handle handle,
                                             const ProfileGraphView& graph) const noexcept
    {
        if (graph.state != GraphRetention::Retained)
        {
            return {};
        }
        const auto& entry = m_Publications[handle.slot];
        const auto& location = graph.key.role == GraphRole::Output ? entry.output : entry.scene;
        return detail::GraphPin(m_Graphs[location.index]);
    }

    ProfileView ProfileInspection::Preview(p::Handle handle) const noexcept
    {
        ProfileView view;
        view.cutoff = m_History.Head();
        view.definitions = m_History.Definitions();
        if (const auto* sample = m_History.Find(handle))
        {
            view.handle = handle;
            view.sample = sample;
            view.scene = Lookup(handle, PrimaryRole(*sample), sample->sceneGraph.id);
            view.output = Lookup(handle, GraphRole::Output, sample->outputGraph.id);
        }
        return view;
    }

    ProfileView FrozenProfile::View() const noexcept
    {
        return m_Snapshot ? m_View : ProfileView{};
    }

    ProfileView ProfileInspection::Selected() const noexcept
    {
        if (m_Frozen.m_Snapshot)
        {
            return m_Frozen.View();
        }
        if (m_Held)
        {
            auto view = Preview(*m_Held);
            view.mode = ProfileMode::Hold;
            return view;
        }
        const auto size = m_History.Size();
        return Preview(size ? m_History.At(size - 1) : p::Handle{});
    }

    SelectionResult ProfileInspection::Hold(p::Handle handle) noexcept
    {
        const auto view = Preview(handle);
        if (!view.sample)
        {
            return {p::Refusal::Invalid};
        }
        if (!(m_Held ? m_History.ReplaceHold(*m_Held, handle) : m_History.Hold(handle)))
        {
            return {p::Refusal::Busy, 1, m_History.PinsAvailable()};
        }
        m_Held = handle;
        m_HeldScene = Lock(handle, view.scene);
        m_HeldOutput = Lock(handle, view.output);
        m_Frozen = {};
        return {};
    }

    SelectionResult ProfileInspection::Freeze()
    {
        const auto view = Selected();
        if (!view.sample)
        {
            return {p::Refusal::Invalid};
        }
        if (m_Frozen.m_Snapshot)
        {
            return {};
        }
        auto snapshot = m_History.Freeze(std::span{&view.handle, 1});
        if (!snapshot.data)
        {
            return {snapshot.refusal, snapshot.required, snapshot.available};
        }
        m_Frozen.m_Snapshot = std::move(snapshot.data);
        m_Frozen.m_Scene = Lock(view.handle, view.scene);
        m_Frozen.m_Output = Lock(view.handle, view.output);
        auto& frozen = m_Frozen.m_View;
        frozen = view;
        frozen.mode = ProfileMode::Freeze;
        frozen.cutoff = m_Frozen.m_Snapshot->cutoff;
        frozen.sample = &m_Frozen.m_Snapshot->members.front();
        frozen.definitions = m_Frozen.m_Snapshot->dictionary;
        return {snapshot.refusal, snapshot.required, snapshot.available};
    }

    SelectionResult ProfileInspection::ResumeHold() noexcept
    {
        if (!m_Frozen.m_Snapshot)
        {
            return {p::Refusal::Invalid};
        }
        return Hold(m_Frozen.m_View.handle);
    }

    void ProfileInspection::ReleaseHold() noexcept
    {
        if (m_Held)
        {
            m_History.Release(*m_Held);
            m_Held.reset();
            m_HeldScene = {};
            m_HeldOutput = {};
        }
    }

    void ProfileInspection::Live() noexcept
    {
        ReleaseHold();
        m_Frozen = {};
    }
}
