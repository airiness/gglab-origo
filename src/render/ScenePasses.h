#pragma once

#include <origo/rendergraph/Execution.h>

#include <cstdint>
#include <span>
#include <utility>
#include <vector>

namespace origo::render::detail
{
    // Register descriptor demand with the pass that owns the bindings. A read view may be
    // shared by commands in one pass, never by different passes. UAV slices are distinct.
    class ScenePasses
    {
    public:
        void Add(uint64_t distinctViews, rendergraph::PassCallback callback)
        {
            m_Callbacks.push_back(std::move(callback));
            m_ViewCount += distinctViews;
        }

        [[nodiscard]] uint64_t GetViewCount() const { return m_ViewCount; }
        [[nodiscard]] std::span<const rendergraph::PassCallback> GetCallbacks() const
        {
            return m_Callbacks;
        }

    private:
        std::vector<rendergraph::PassCallback> m_Callbacks;
        uint64_t m_ViewCount = 0;
    };
}
