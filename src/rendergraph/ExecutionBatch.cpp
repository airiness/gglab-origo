#include <origo/rendergraph/Execution.h>

#include <origo/core/DevAssert.h>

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

    ExecutionBatch::ExecutionBatch(rhi::Queue& queue, rhi::CommandList list,
                                   SynchronizationPlan sync)
        : m_Queue(&queue), m_List(std::move(list)), m_Sync(std::move(sync))
    {
    }

    ExecutionBatch::ExecutionBatch(ExecutionBatch&& other) noexcept
        : m_Queue(std::exchange(other.m_Queue, nullptr)), m_List(std::move(other.m_List)),
          m_Sync(std::move(other.m_Sync)), m_Updates(std::move(other.m_Updates)),
          m_Readbacks(std::move(other.m_Readbacks)), m_Error(std::move(other.m_Error)),
          m_CancelOnly(other.m_CancelOnly)
    {
        other.m_List.reset();
    }

    ExecutionBatch::~ExecutionBatch()
    {
        ORIGO_DEV_ASSERT(!m_List);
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
        return SubmittedGraph{point, std::move(m_Readbacks)};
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
            }
            return std::move(*error);
        }
        m_List.reset();
        m_Updates.clear();
        m_Readbacks.clear();
        return {};
    }
}
