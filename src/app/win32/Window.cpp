#include <origo/app/Window.h>
#include <origo/platform/Win32Window.h>
#include <origo/rhi/win32/Surface.h>

#include <format>
#include <stdexcept>
#include <utility>

namespace origo::app
{
    namespace
    {
        std::string DescribeWindow(const platform::WindowError& error)
        {
            return std::format("{}: Win32 error {}", error.operation, error.nativeCode);
        }

        void Check(const std::optional<platform::WindowError>& error)
        {
            if (error)
            {
                throw std::runtime_error(DescribeWindow(*error));
            }
        }

        template <typename Value>
        Value TakeWindow(std::variant<Value, platform::WindowError> result)
        {
            if (const auto* error = std::get_if<platform::WindowError>(&result))
            {
                throw std::runtime_error(DescribeWindow(*error));
            }
            return std::get<Value>(std::move(result));
        }
    }

    struct Window::Impl
    {
        std::unique_ptr<platform::Win32Window> window;
    };

    Window::Window(const WindowDesc& desc) : m_Impl(std::make_unique<Impl>())
    {
        m_Impl->window = TakeWindow(platform::Win32Window::Create(
            {desc.id, desc.title, desc.clientExtent, desc.showWithoutActivation,
             desc.capturePointerOnPress, desc.preciseEventWait}));
    }

    Window::~Window() = default;

    std::variant<rhi::Surface, rhi::RhiError> Window::CreateSurface(rhi::Instance& instance) const
    {
        const auto handle = m_Impl->window->GetNativeHandle();
        return rhi::win32::CreateSurface(instance, {handle.hwnd, handle.hinstance});
    }

    void Window::RestorePlacement(const platform::WindowPlacement& placement)
    {
        Check(m_Impl->window->RestorePlacement(placement));
    }

    platform::WindowPlacement Window::GetPlacement() const
    {
        return TakeWindow(m_Impl->window->GetPlacement());
    }

    bool Window::ConsumeThreadQuit()
    {
        return platform::Win32Window::ConsumeThreadQuit();
    }

    void Window::Show()
    {
        Check(m_Impl->window->Show());
    }

    platform::ClientExtent Window::GetClientExtent() const
    {
        return TakeWindow(m_Impl->window->GetClientExtent());
    }

    std::span<const platform::WindowEvent> Window::PumpEvents()
    {
        return TakeWindow(m_Impl->window->PumpEvents());
    }

    bool Window::HasThreadQuit() const
    {
        return m_Impl->window->HasThreadQuit();
    }

    void Window::WaitForEvents(std::optional<uint32_t> timeoutMs)
    {
        Check(m_Impl->window->WaitForEvents(timeoutMs));
    }

    void Window::WaitForEventsWithTimeout(std::optional<std::chrono::nanoseconds> timeout)
    {
        Check(m_Impl->window->WaitForEventsWithTimeout(timeout));
    }
}
