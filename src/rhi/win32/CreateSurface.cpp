#include <origo/rhi/win32/Surface.h>

#include "Backend.h"
#include "WindowBorrow.h"

#include <utility>

namespace origo::rhi::win32
{
    std::variant<Surface, RhiError> CreateSurface(Instance& instance, Win32WindowHandle window)
    {
        auto& backend = InstanceAssembly::GetBackend(instance);
        auto result = backend.CreateSurface({window.hwnd, window.hinstance});
        if (auto* error = std::get_if<RhiError>(&result))
        {
            return std::move(*error);
        }
        return InstanceAssembly::AssembleSurface(
            instance, std::get<std::unique_ptr<detail::SurfaceBackend>>(std::move(result)));
    }
}
