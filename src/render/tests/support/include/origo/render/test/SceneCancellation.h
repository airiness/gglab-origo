#pragma once

#include <origo/core/Require.h>
#include <origo/rendergraph/Execution.h>

#include <functional>

namespace origo::render::test
{
    struct CancelControl
    {
        CancelControl()
        {
            core::Require(!active, "Only one cancellation script may be active per thread");
            active = this;
        }

        ~CancelControl()
        {
            if (active == this)
            {
                active = nullptr;
            }
        }

        CancelControl(const CancelControl&) = delete;
        CancelControl& operator=(const CancelControl&) = delete;

        inline static thread_local CancelControl* active = nullptr;
        bool allow = false;
        size_t attempts = 0;
        const rendergraph::ExecutionBatch* original = nullptr;
        std::function<void()> beforeCancel;
    };
}
