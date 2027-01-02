#pragma once

namespace origo::rhi::detail
{
    // Valid only during synchronous dispatch on the instance's owning thread.
    struct WindowBorrow
    {
        void* hwnd;
        void* hinstance;
    };
}
