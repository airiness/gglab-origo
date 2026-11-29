#include <origo/rendergraph/Execution.h>

#include "ResourceRange.h"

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

    ImportedResource::ImportedResource(Handle handle, ImportSnapshot state,
                                       std::optional<rhi::SyncPoint> lastUse)
        : m_Handle(handle), m_Snapshot(std::move(state)), m_LastUse(lastUse)
    {
    }

    std::optional<rhi::RhiError> ImportedResource::WriteBuffer(rhi::Device& device,
                                                               uint64_t offsetBytes,
                                                               std::span<const std::byte> bytes)
    {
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
            BufferRange{0, std::get<rhi::BufferDesc>(description).sizeBytes};
        const ResourceRange requested = BufferRange{offsetBytes, bytes.size()};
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

    ExecutionBatch::ExecutionBatch(rhi::Queue& queue, rhi::CommandList list,
                                   SynchronizationPlan sync)
        : m_Queue(&queue), m_List(std::move(list)), m_Sync(std::move(sync))
    {
    }

    ExecutionBatch::ExecutionBatch(ExecutionBatch&& other) noexcept
        : m_Queue(std::exchange(other.m_Queue, nullptr)), m_List(std::move(other.m_List)),
          m_Sync(std::move(other.m_Sync)), m_Updates(std::move(other.m_Updates)),
          m_Readbacks(std::move(other.m_Readbacks)), m_Pool(std::exchange(other.m_Pool, nullptr)),
          m_Leases(std::move(other.m_Leases)), m_Run(std::move(other.m_Run)),
          m_Captures(std::move(other.m_Captures)), m_Error(std::move(other.m_Error)),
          m_CancelOnly(other.m_CancelOnly)
    {
        other.m_List.reset();
    }

    ExecutionBatch::~ExecutionBatch()
    {
        ORIGO_DEV_ASSERT(!m_List);
        m_List.reset();
        SettlePool({}, false);
    }

    void ExecutionBatch::SettlePool(std::optional<rhi::SyncPoint> point, bool faulted) noexcept
    {
        if (!m_Pool)
        {
            return;
        }
        m_Pool->m_Faulted |= faulted;
        for (auto& lease : m_Leases)
        {
            auto& entry = *lease.entry;
            if (point)
            {
                entry.access = std::move(lease.final);
                entry.lastUse = point;
            }
            entry.leased = false;
        }
        m_Leases.clear();
        m_Pool = nullptr;
    }

    std::variant<SubmittedGraph, SubmitNotEnqueued, rhi::RhiError> ExecutionBatch::Submit()
    {
        if (!m_List || m_CancelOnly)
        {
            return Unavailable("submit graph");
        }

        auto submitted = m_Queue->Submit(std::move(*m_List));
        if (auto* rejected = std::get_if<rhi::NotEnqueued>(&submitted))
        {
            m_List.emplace(std::move(rejected->list));
            return SubmitNotEnqueued{std::move(rejected->error)};
        }
        if (auto* error = std::get_if<rhi::RhiError>(&submitted))
        {
            m_CancelOnly = true;
            if (IsTerminal(*error))
            {
                m_List.reset();
                SettlePool({}, true);
                for (auto& capture : m_Captures)
                {
                    capture.Quarantine(error->kind);
                }
                m_Captures.clear();
            }
            return std::move(*error);
        }

        const auto point = std::get<rhi::SyncPoint>(submitted);
        static_assert(std::is_nothrow_move_assignable_v<ImportSnapshot>);
        for (auto& update : m_Updates)
        {
            update.resource->m_Snapshot = std::move(update.snapshot);
            update.resource->m_LastUse = point;
        }
        m_Updates.clear();
        m_List.reset();
        SettlePool(point, false);
        m_Run.point = point;
        for (auto& capture : m_Captures)
        {
            capture.SetSubmitted(point);
        }
        return SubmittedGraph{point, std::move(m_Readbacks), std::move(m_Captures)};
    }

    std::optional<rhi::RhiError> ExecutionBatch::Cancel()
    {
        if (!m_List)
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
            if (IsTerminal(*error))
            {
                m_List.reset();
                SettlePool({}, true);
                for (auto& capture : m_Captures)
                {
                    capture.Quarantine(error->kind);
                }
                m_Captures.clear();
            }
            return std::move(*error);
        }
        m_List.reset();
        SettlePool({}, false);
        m_Updates.clear();
        m_Readbacks.clear();
        m_Captures.clear();
        return {};
    }
}
