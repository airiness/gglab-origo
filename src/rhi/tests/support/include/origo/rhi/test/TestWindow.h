#pragma once
#include <origo/platform/Win32Window.h>
#include <origo/rhi/Instance.h>
#include <origo/rhi/Swapchain.h>
#include <functional>
#include <string_view>

namespace origo::rhi::tests
{
    using TestWindowBody = std::function<void(platform::Win32Window&, Device&, Swapchain&)>;
    int WithTestWindow(BackendKind backend, const std::optional<AdapterRequest>& request,
                       std::string_view desktop, std::optional<BindlessDesc> bindings,
                       const TestWindowBody& body);
}
