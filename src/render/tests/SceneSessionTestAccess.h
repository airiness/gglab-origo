#pragma once

#include "SceneSessionImpl.h"

namespace origo::render::detail
{
    struct SceneSessionTestAccess
    {
        static void SetBudget(SceneSession& session, uint64_t bytes, size_t groups = 2)
        {
            session.m_Impl->maxOutstandingBytes = bytes;
            session.m_Impl->maxOutstandingGroups = groups;
        }

        static std::variant<SceneViewReceipt, SceneSessionError>
        Submit(SceneSession& session, const SceneViewRequest& request, FixedGeometryWork work)
        {
            return session.SubmitViewInternal(request, &work);
        }

        static auto& Probes(SceneSession& session)
        {
            return session.m_Impl->probes.front().readbacks;
        }
        static auto& Fixed(SceneSession& session)
        {
            return *session.m_Impl->geometryWork.front().fixed;
        }
    };
}
