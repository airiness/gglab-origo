#include <origo/rendergraph/Execution.h>

#include "ResourceRange.h"
#include "TimingSlot.h"

#include <origo/core/DevAssert.h>
#include <origo/rhi/Device.h>

#include <algorithm>
#include <limits>
#include <type_traits>

namespace origo::rendergraph
{
    namespace
    {
        rhi::RhiError Unavailable(const char* operation)
        {
            return {operation,
                    "the graph batch cannot perform this operation",
                    {},
                    rhi::RhiErrorKind::InvalidUsage};
        }

        bool IsTerminal(const rhi::RhiError& error)
        {
            return error.kind == rhi::RhiErrorKind::DeviceLost ||
                   error.kind == rhi::RhiErrorKind::ExecutionUnknown;
        }
    }

    void ExecutionObservation::Reset() noexcept
    {
        result = {};
#if !defined(ORIGO_DISABLE_PROFILING)
        if (commands)
        {
            *commands = {};
        }
#endif
    }

    void ExecutionBatch::TransferRecording(GraphRunRecord& run,
                                           SynchronizationPlan* synchronization) && noexcept
    {
        ORIGO_DEV_ASSERT(!HasPendingList());
        run.schemaVersion = m_Recording->run.schemaVersion;
        run.passes.swap(m_Recording->run.passes);
        run.allocations.swap(m_Recording->run.allocations);
        run.barriers.swap(m_Recording->run.barriers);
        run.captures.swap(m_Recording->run.captures);
        run.commands.swap(m_Recording->run.commands);
        run.inputStatus = m_Recording->run.inputStatus;
        run.shaderInputs.swap(m_Recording->run.shaderInputs);
        run.point = m_Recording->run.point;
        if (synchronization)
        {
            synchronization->hazards.swap(m_Recording->sync.hazards);
            synchronization->barriers.swap(m_Recording->sync.barriers);
            synchronization->finalAccess.swap(m_Recording->sync.finalAccess);
            synchronization->observations.swap(m_Recording->sync.observations);
        }
    }

    ImportedResource::ImportedResource(Handle handle, ImportSnapshot state,
                                       std::optional<rhi::SyncPoint> lastUse)
        : m_Handle(handle), m_Snapshot(std::move(state)), m_LastUse(lastUse)
    {
    }

    std::optional<rhi::RhiError> ImportedResource::WriteBuffer(rhi::Device& device,
                                                               uint64_t offsetBytes,
                                                               std::span<const std::byte> bytes)
    {
        if (const auto frozen = m_Frozen.lock(); frozen && frozen->IsActive())
        {
            return Unavailable("write frozen imported buffer");
        }
        const auto* buffer = std::get_if<rhi::BufferHandle>(&m_Handle);
        if (!buffer || (m_LastUse && !device.GetGraphicsQueue().Owns(*m_LastUse)))
        {
            return Unavailable("write imported buffer");
        }
        auto description = device.GetBufferDesc(*buffer);
        if (auto* error = std::get_if<rhi::RhiError>(&description))
        {
            return std::move(*error);
        }
        const ResourceRange whole =
            rhi::BufferRange{0, std::get<rhi::BufferDesc>(description).sizeBytes};
        const ResourceRange requested = rhi::BufferRange{offsetBytes, bytes.size()};
        const auto bound = m_Snapshot.borrowedRange.value_or(whole);
        if (!detail::Contains(whole, bound) || !detail::Contains(bound, requested))
        {
            return Unavailable("write imported buffer range");
        }

        ImportSnapshot next{m_Snapshot.stateRevision, m_Snapshot.borrowedRange, {}};
        for (const auto& old : m_Snapshot.ranges)
        {
            if (!detail::Contains(bound, old.range))
            {
                return Unavailable("write imported buffer snapshot");
            }
            next.stateRevision = std::max(next.stateRevision, old.contentRevision.value_or(0));
            if (auto overlap = detail::Intersect(old.range, requested))
            {
                for (auto remainder : detail::Subtract(old.range, *overlap))
                {
                    next.ranges.push_back({std::move(remainder), old.contentRevision});
                }
            }
            else
            {
                next.ranges.push_back({old.range, old.contentRevision});
            }
        }
        if (next.stateRevision == std::numeric_limits<uint64_t>::max())
        {
            return Unavailable("advance imported buffer revision");
        }
        ++next.stateRevision;
        next.ranges.push_back({requested, next.stateRevision});
        std::ranges::sort(next.ranges, detail::RangeLess, &ImportedRange::range);

        auto error = device.WriteBuffer(*buffer, offsetBytes, bytes);
        if (error && error->kind != rhi::RhiErrorKind::Backend)
        {
            return error;
        }
        if (error)
        {
            std::ranges::find(next.ranges, requested, &ImportedRange::range)
                ->contentRevision.reset();
        }
        // Device::WriteBuffer checked the whole buffer for pending and GPU uses.
        m_Snapshot = std::move(next);
        return error;
    }

    ExecutionBatch::ExecutionBatch(rhi::Queue& queue)
        : m_Queue(&queue), m_Recording(std::make_unique<Recording>())
    {
    }

    ExecutionBatch::ExecutionBatch(ExecutionBatch&& other) noexcept
        : m_Queue(std::exchange(other.m_Queue, nullptr)), m_List(std::move(other.m_List)),
          m_Swapchain(std::exchange(other.m_Swapchain, nullptr)), m_Image(std::move(other.m_Image)),
          m_Recording(std::move(other.m_Recording)),
          m_Timing(std::exchange(other.m_Timing, nullptr)), m_Failure(other.m_Failure),
          m_Pool(std::exchange(other.m_Pool, nullptr)), m_CancelOnly(other.m_CancelOnly),
          m_Execution(std::exchange(other.m_Execution, {}))
    {
        other.m_List.reset();
        other.m_Image.reset();
    }

    ExecutionBatch::~ExecutionBatch()
    {
        ORIGO_DEV_ASSERT(!m_List && !m_Image);
        m_List.reset();
        if (m_Timing)
        {
            // A preflight reservation can outlive a failed queue.Begin.
            m_Timing->Cancel();
        }
        SettlePool({}, false);
    }

    void ExecutionBatch::SettlePool(std::optional<rhi::SyncPoint> point, bool faulted) noexcept
    {
        if (!m_Pool)
        {
            return;
        }
        m_Pool->m_Faulted |= faulted;
        for (auto& lease : m_Recording->leases)
        {
            auto& entry = *lease.entry;
            if (point)
            {
                entry.access = std::move(lease.final);
                entry.lastUse = point;
            }
            entry.leased = false;
        }
        m_Recording->leases.clear();
        m_Pool = nullptr;
    }

    std::variant<SubmittedGraph, SubmitNotEnqueued, rhi::RhiError>
    ExecutionBatch::Submit(ExecutionObservation* observation)
    {
        auto submitted = SubmitOffscreen(observation);
        if (const auto* point = std::get_if<rhi::SyncPoint>(&submitted))
        {
            return SubmittedGraph{*point, std::move(m_Recording->readbacks),
                                  std::move(m_Recording->captures)};
        }
        if (auto* rejected = std::get_if<SubmitNotEnqueued>(&submitted))
        {
            return std::move(*rejected);
        }
        return std::get<rhi::RhiError>(std::move(submitted));
    }

    std::variant<rhi::SyncPoint, SubmitNotEnqueued, rhi::RhiError>
    ExecutionBatch::Submit(std::vector<RecordedReadback>& readbacks,
                           std::vector<CaptureReadback>& captures,
                           ExecutionObservation* observation)
    {
        auto submitted = SubmitOffscreen(observation);
        if (std::holds_alternative<rhi::SyncPoint>(submitted))
        {
            TransferReadbacks(readbacks, captures);
        }
        return submitted;
    }

    void ExecutionBatch::TransferReadbacks(std::vector<RecordedReadback>& readbacks,
                                           std::vector<CaptureReadback>& captures) noexcept
    {
        readbacks.clear();
        captures.clear();
        readbacks.swap(m_Recording->readbacks);
        captures.swap(m_Recording->captures);
    }

    std::variant<rhi::SyncPoint, SubmitNotEnqueued, rhi::RhiError>
    ExecutionBatch::SubmitOffscreen(ExecutionObservation* observation)
    {
        if (observation)
        {
            observation->result = {};
        }
        if (!m_List || m_Swapchain || m_CancelOnly)
        {
            return Unavailable("submit graph");
        }

        BeginSubmission(observation);
        auto submitted = [&]
        {
            ORIGO_PROFILE_SCOPE(observation && m_Execution.key.submission ? observation->cpu
                                                                          : profiling::Context{},
                                observation->submitScope);
            return m_Queue->Submit(std::move(*m_List));
        }();
        if (auto* rejected = std::get_if<rhi::NotEnqueued>(&submitted))
        {
            m_List.emplace(std::move(rejected->list));
            Report(observation, ExecutionStatus::NotEnqueued);
            return SubmitNotEnqueued{std::move(rejected->error)};
        }
        if (auto* error = std::get_if<rhi::RhiError>(&submitted))
        {
            Report(observation, ExecutionStatus::Failed);
            KeepCancellationOrQuarantine(*error);
            return std::move(*error);
        }

        const auto point = std::get<rhi::SyncPoint>(submitted);
        SettleSubmission(point);
        Report(observation, ExecutionStatus::Submitted);
        return point;
    }

    std::variant<rhi::SubmittedImage, SubmitNotEnqueued, rhi::RhiError>
    ExecutionBatch::SubmitWindow(std::vector<RecordedReadback>& readbacks,
                                 std::vector<CaptureReadback>& captures,
                                 ExecutionObservation* observation)
    {
        if (observation)
        {
            observation->result = {};
        }
        if (!m_List || !m_Image || m_CancelOnly)
        {
            return Unavailable("submit window graph");
        }
        BeginSubmission(observation);
        auto submitted = [&]
        {
            ORIGO_PROFILE_SCOPE(observation && m_Execution.key.submission ? observation->cpu
                                                                          : profiling::Context{},
                                observation->submitScope);
            return m_Queue->Submit(std::move(*m_List), std::move(*m_Image));
        }();
        if (auto* rejected = std::get_if<rhi::ImageNotEnqueued>(&submitted))
        {
            m_List.emplace(std::move(rejected->list));
            m_Image.emplace(std::move(rejected->image));
            Report(observation, ExecutionStatus::NotEnqueued);
            return SubmitNotEnqueued{std::move(rejected->error)};
        }
        if (auto* error = std::get_if<rhi::RhiError>(&submitted))
        {
            Report(observation, ExecutionStatus::Failed);
            KeepCancellationOrQuarantine(*error);
            return std::move(*error);
        }
        auto& image = std::get<rhi::SubmittedImage>(submitted);
        SettleSubmission(image.point);
        Report(observation, ExecutionStatus::Submitted);
        TransferReadbacks(readbacks, captures);
        return std::move(image);
    }

    void ExecutionBatch::BeginSubmission(ExecutionObservation* observation) noexcept
    {
        if (m_Timing)
        {
            m_Timing->started = std::chrono::steady_clock::now();
        }
        auto& key = m_Execution.key;
        key.submission = 0;
        if (observation && key.graph && key.run == observation->ids.Run() &&
            key.operation == observation->operation)
        {
            key.submission = observation->ids.Next();
        }
    }

    void ExecutionBatch::Report(ExecutionObservation* observation, ExecutionStatus status) noexcept
    {
        const auto& key = m_Execution.key;
        if (!key.graph)
        {
            return;
        }
        m_Execution.status = status;
        if (status == ExecutionStatus::Submitted && m_Recording->run.point &&
            m_Queue->Owns(*m_Recording->run.point))
        {
            m_Execution.point = m_Recording->run.point->GetValue();
        }
        if (observation && key.run == observation->ids.Run() &&
            key.operation == observation->operation)
        {
            observation->result = m_Execution;
        }
    }

    void ExecutionBatch::SettleSubmission(rhi::SyncPoint point) noexcept
    {
        static_assert(std::is_nothrow_move_assignable_v<ImportSnapshot>);
        for (auto& update : m_Recording->updates)
        {
            update.resource->m_Snapshot = std::move(update.snapshot);
            update.resource->m_LastUse = point;
        }
        m_Recording->updates.clear();
        m_List.reset();
        m_Image.reset();
        SettlePool(point, false);
        m_Recording->run.point = point;
        if (m_Timing)
        {
            std::exchange(m_Timing, nullptr)->Submit(point, m_Execution.key);
        }
        for (auto& capture : m_Recording->captures)
        {
            capture.SetSubmitted(point);
        }
    }

    std::optional<rhi::RhiError> ExecutionBatch::Cancel()
    {
        if (!m_List || m_Swapchain)
        {
            return Unavailable("cancel graph");
        }
        m_CancelOnly = true;
        auto cancelled = m_Queue->Cancel(std::move(*m_List));
        if (auto* rejected = std::get_if<rhi::NotEnqueued>(&cancelled))
        {
            m_List.emplace(std::move(rejected->list));
            return std::move(rejected->error);
        }
        if (auto* error = std::get_if<rhi::RhiError>(&cancelled))
        {
            KeepCancellationOrQuarantine(*error);
            return std::move(*error);
        }
        SettleCancellation();
        return {};
    }

    std::variant<rhi::ReturnedImage, rhi::ReleasedImage, ReturnNotEnqueued, rhi::RhiError>
    ExecutionBatch::CancelWindow()
    {
        if (!m_List || !m_Image)
        {
            return Unavailable("cancel window graph");
        }
        m_CancelOnly = true;
        auto returned = m_Swapchain->CancelAcquired(std::move(*m_Image), std::move(*m_List));
        if (auto* rejected = std::get_if<rhi::CancelNotEnqueued>(&returned))
        {
            m_List.emplace(std::move(rejected->list));
            m_Image.emplace(std::move(rejected->image));
            return ReturnNotEnqueued{std::move(rejected->error)};
        }
        if (auto* error = std::get_if<rhi::RhiError>(&returned))
        {
            // Backend failures preparing the return have not enqueued work. Failures with
            // uncertain execution are reported separately and must still quarantine the batch.
            if (error->kind == rhi::RhiErrorKind::Backend)
            {
                return ReturnNotEnqueued{std::move(*error)};
            }
            KeepCancellationOrQuarantine(*error);
            return std::move(*error);
        }
        SettleCancellation();
        if (auto* enqueued = std::get_if<rhi::ReturnedImage>(&returned))
        {
            return std::move(*enqueued);
        }
        return rhi::ReleasedImage{};
    }

    void ExecutionBatch::SettleCancellation() noexcept
    {
        Report(nullptr, ExecutionStatus::Cancelled);
        if (m_Timing)
        {
            std::exchange(m_Timing, nullptr)->Cancel();
        }
        m_List.reset();
        m_Image.reset();
        SettlePool({}, false);
        m_Recording->updates.clear();
        m_Recording->readbacks.clear();
        m_Recording->captures.clear();
    }

    void ExecutionBatch::KeepCancellationOrQuarantine(const rhi::RhiError& error) noexcept
    {
        m_CancelOnly = true;
        if (IsTerminal(error))
        {
            m_List.reset();
            m_Image.reset();
            SettlePool({}, true);
            if (m_Timing)
            {
                std::exchange(m_Timing, nullptr)->Cancel(error.kind);
            }
            for (auto& capture : m_Recording->captures)
            {
                capture.Quarantine(error.kind);
            }
            m_Recording->updates.clear();
            m_Recording->readbacks.clear();
            m_Recording->captures.clear();
        }
    }
}
