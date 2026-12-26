#include "EventWait.h"

#include <origo/platform/Win32Window.h>

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <windowsx.h>

#include <limits>
#include <utility>
#include <vector>

namespace origo::platform
{
    namespace
    {
        constexpr DWORD kWindowStyle = WS_OVERLAPPEDWINDOW;

        Key TranslateKey(WPARAM value)
        {
            switch (value)
            {
            case VK_BACK:
                return Key::Backspace;
            case VK_TAB:
                return Key::Tab;
            case VK_RETURN:
                return Key::Enter;
            case VK_ESCAPE:
                return Key::Escape;
            case VK_SPACE:
                return Key::Space;
            case VK_END:
                return Key::End;
            case VK_HOME:
                return Key::Home;
            case VK_LEFT:
                return Key::Left;
            case VK_UP:
                return Key::Up;
            case VK_RIGHT:
                return Key::Right;
            case VK_DOWN:
                return Key::Down;
            case VK_DELETE:
                return Key::Delete;
            case VK_SHIFT:
                return Key::Shift;
            case VK_CONTROL:
                return Key::Control;
            case VK_MENU:
                return Key::Alt;
            case 'A':
                return Key::A;
            case 'C':
                return Key::C;
            case 'V':
                return Key::V;
            case 'X':
                return Key::X;
            case 'Y':
                return Key::Y;
            case 'Z':
                return Key::Z;
            default:
                return Key::Unknown;
            }
        }

        WindowError LastError(std::string_view operation)
        {
            return {operation, GetLastError()};
        }
    }

    struct Win32Window::Impl
    {
        ~Impl()
        {
            if (eventTimer)
            {
                CloseHandle(eventTimer);
            }
            if (window)
            {
                SetWindowLongPtrW(window, GWLP_USERDATA, 0);
                DestroyWindow(window);
            }
        }

        void Record(WindowEvent event) noexcept
        {
            try
            {
                pending.push_back(std::move(event));
            }
            catch (...)
            {
                // Report the allocation failure at the pump boundary instead of unwinding Win32.
                eventStorageFailed = true;
            }
        }

        void RecordButton(HWND handle, PointerButton button, bool pressed, WPARAM state,
                          LPARAM position) noexcept
        {
            Record(PointerButtonChanged{button, pressed, GET_X_LPARAM(position),
                                        GET_Y_LPARAM(position)});
            if (!capturePointerOnPress)
            {
                return;
            }
            if (pressed)
            {
                SetCapture(handle);
            }
            else if ((state & (MK_LBUTTON | MK_MBUTTON | MK_RBUTTON)) == 0 &&
                     GetCapture() == handle)
            {
                ReleaseCapture();
            }
        }

        static LRESULT CALLBACK HandleMessage(HWND handle, UINT message, WPARAM wparam,
                                              LPARAM lparam) noexcept
        {
            if (message == WM_NCCREATE)
            {
                const auto* created = reinterpret_cast<const CREATESTRUCTW*>(lparam);
                SetWindowLongPtrW(handle, GWLP_USERDATA,
                                  reinterpret_cast<LONG_PTR>(created->lpCreateParams));
            }
            auto* self = reinterpret_cast<Impl*>(GetWindowLongPtrW(handle, GWLP_USERDATA));
            if (!self)
            {
                return DefWindowProcW(handle, message, wparam, lparam);
            }

            switch (message)
            {
            case WM_CLOSE:
                // The host tears down presentation before releasing the window.
                self->Record(WindowCloseRequested{});
                return 0;
            case WM_SIZE:
                if (wparam == SIZE_MINIMIZED)
                {
                    self->Record(WindowMinimized{});
                }
                break;
            case WM_SETFOCUS:
            case WM_KILLFOCUS:
                self->Record(FocusChanged{message == WM_SETFOCUS});
                break;
            case WM_MOUSEMOVE:
            {
                TRACKMOUSEEVENT tracking{sizeof(TRACKMOUSEEVENT), TME_LEAVE, handle, 0};
                TrackMouseEvent(&tracking);
                self->Record(PointerMoved{GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam)});
                break;
            }
            case WM_MOUSEWHEEL:
            case WM_MOUSEHWHEEL:
            {
                const auto delta = static_cast<float>(GET_WHEEL_DELTA_WPARAM(wparam)) / WHEEL_DELTA;
                POINT position{GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam)};
                if (!ScreenToClient(handle, &position))
                {
                    return 0;
                }
                self->Record(message == WM_MOUSEHWHEEL
                                 ? PointerScrolled{delta, 0, position.x, position.y}
                                 : PointerScrolled{0, delta, position.x, position.y});
                return 0;
            }
            case WM_MOUSELEAVE:
                self->Record(PointerLeft{});
                break;
            case WM_LBUTTONDOWN:
            case WM_LBUTTONUP:
                self->RecordButton(handle, PointerButton::Left, message == WM_LBUTTONDOWN, wparam,
                                   lparam);
                break;
            case WM_MBUTTONDOWN:
            case WM_MBUTTONUP:
                self->RecordButton(handle, PointerButton::Middle, message == WM_MBUTTONDOWN, wparam,
                                   lparam);
                break;
            case WM_RBUTTONDOWN:
            case WM_RBUTTONUP:
                self->RecordButton(handle, PointerButton::Right, message == WM_RBUTTONDOWN, wparam,
                                   lparam);
                break;
            case WM_CAPTURECHANGED:
                self->Record(PointerCaptureLost{});
                break;
            case WM_KEYDOWN:
            case WM_KEYUP:
            case WM_SYSKEYDOWN:
            case WM_SYSKEYUP:
                // Only forward transitions. A held Enter must not activate a new window.
                // TranslateMessage still delivers repeated text through WM_CHAR.
                if (message == WM_KEYUP || message == WM_SYSKEYUP || !(lparam & (1L << 30)))
                {
                    self->Record(KeyChanged{TranslateKey(wparam),
                                            message == WM_KEYDOWN || message == WM_SYSKEYDOWN});
                }
                break;
            case WM_CHAR:
                self->Record(TextInput{static_cast<char16_t>(wparam)});
                break;
            }
            return DefWindowProcW(handle, message, wparam, lparam);
        }

        bool threadQuit = false;
        bool maximizeOnShow = false;
        HANDLE eventTimer = nullptr;
        HWND window = nullptr;
        HINSTANCE instance = nullptr;
        bool showWithoutActivation = false;
        bool capturePointerOnPress = true;
        bool eventStorageFailed = false;
        std::vector<WindowEvent> pending;
        std::vector<WindowEvent> delivered;
    };

    Win32Window::Win32Window(std::unique_ptr<Impl> impl) : m_Impl(std::move(impl))
    {
    }

    Win32Window::~Win32Window() = default;

    std::variant<std::unique_ptr<Win32Window>, WindowError>
    Win32Window::Create(const Win32WindowDesc& desc)
    {
        const HINSTANCE instance = GetModuleHandleW(nullptr);
        if (!instance)
        {
            return LastError("GetModuleHandleW");
        }
        WNDCLASSW windowClass{};
        windowClass.lpfnWndProc = Impl::HandleMessage;
        windowClass.hInstance = instance;
        windowClass.hCursor = LoadCursor(nullptr, IDC_ARROW);
        windowClass.lpszClassName = desc.className;
        if (!RegisterClassW(&windowClass))
        {
            const auto error = LastError("RegisterClassW");
            WNDCLASSW registered{};
            if (error.nativeCode != ERROR_CLASS_ALREADY_EXISTS ||
                !GetClassInfoW(instance, desc.className, &registered) ||
                registered.lpfnWndProc != windowClass.lpfnWndProc)
            {
                return error;
            }
        }

        const DWORD extendedStyle = desc.showWithoutActivation ? WS_EX_NOACTIVATE : 0;
        RECT border{};
        if (!AdjustWindowRectEx(&border, kWindowStyle, FALSE, extendedStyle))
        {
            return LastError("AdjustWindowRectEx");
        }
        const int64_t width = int64_t{desc.clientExtent.width} + border.right - border.left;
        const int64_t height = int64_t{desc.clientExtent.height} + border.bottom - border.top;
        if (desc.clientExtent.width == 0 || desc.clientExtent.height == 0 ||
            width > std::numeric_limits<int>::max() || height > std::numeric_limits<int>::max())
        {
            return WindowError{"create window", ERROR_INVALID_PARAMETER};
        }

        auto impl = std::make_unique<Impl>();
        impl->instance = instance;
        impl->showWithoutActivation = desc.showWithoutActivation;
        impl->capturePointerOnPress = desc.capturePointerOnPress;
        if (desc.preciseEventWait)
        {
            // A missing high-resolution timer leaves the normal message timeout available.
            impl->eventTimer =
                CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION,
                                       TIMER_MODIFY_STATE | SYNCHRONIZE);
        }
        impl->window =
            CreateWindowExW(extendedStyle, desc.className, desc.title, kWindowStyle, CW_USEDEFAULT,
                            CW_USEDEFAULT, static_cast<int>(width), static_cast<int>(height),
                            nullptr, nullptr, instance, impl.get());
        if (!impl->window)
        {
            return LastError("CreateWindowExW");
        }
        return std::unique_ptr<Win32Window>(new Win32Window(std::move(impl)));
    }

    std::optional<WindowError> Win32Window::Show()
    {
        if (!m_Impl->showWithoutActivation)
        {
            ShowWindow(m_Impl->window, m_Impl->maximizeOnShow ? SW_SHOWMAXIMIZED : SW_SHOWNORMAL);
        }
        else if (!SetWindowPos(m_Impl->window, HWND_BOTTOM, 0, 0, 0, 0,
                               SWP_SHOWWINDOW | SWP_NOACTIVATE | SWP_NOMOVE | SWP_NOSIZE))
        {
            return LastError("SetWindowPos (background window)");
        }
        return {};
    }

    std::variant<WindowPlacement, WindowError> Win32Window::GetPlacement() const
    {
        WINDOWPLACEMENT placement{};
        placement.length = sizeof(placement);
        if (!GetWindowPlacement(m_Impl->window, &placement))
        {
            return LastError("GetWindowPlacement");
        }
        const auto& r = placement.rcNormalPosition;
        return WindowPlacement{r.left, r.top, r.right, r.bottom,
                               placement.showCmd == SW_SHOWMAXIMIZED};
    }

    std::optional<WindowError> Win32Window::RestorePlacement(const WindowPlacement& placement)
    {
        WINDOWPLACEMENT native{};
        native.length = sizeof(native);
        native.showCmd = SW_HIDE;
        native.rcNormalPosition = {placement.left, placement.top, placement.right,
                                   placement.bottom};
        if (!SetWindowPlacement(m_Impl->window, &native))
        {
            return LastError("SetWindowPlacement");
        }
        m_Impl->maximizeOnShow = placement.maximized;
        return {};
    }

    bool Win32Window::ConsumeThreadQuit()
    {
        MSG message{};
        return PeekMessageW(&message, nullptr, WM_QUIT, WM_QUIT, PM_REMOVE) != 0;
    }

    NativeWindowHandle Win32Window::GetNativeHandle() const
    {
        return {m_Impl->window, m_Impl->instance};
    }

    std::variant<ClientExtent, WindowError> Win32Window::GetClientExtent() const
    {
        RECT client{};
        if (!GetClientRect(m_Impl->window, &client))
        {
            return LastError("GetClientRect");
        }
        if (IsIconic(m_Impl->window))
        {
            return ClientExtent{};
        }
        return ClientExtent{static_cast<uint32_t>(client.right),
                            static_cast<uint32_t>(client.bottom)};
    }

    std::variant<std::span<const WindowEvent>, WindowError> Win32Window::PumpEvents()
    {
        MSG message{};
        while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE))
        {
            if (message.message == WM_QUIT)
            {
                m_Impl->threadQuit = true;
                m_Impl->Record(WindowThreadQuit{});
                break;
            }
            TranslateMessage(&message);
            DispatchMessageW(&message);
        }
        if (m_Impl->eventStorageFailed)
        {
            return WindowError{"record window events", ERROR_NOT_ENOUGH_MEMORY};
        }
        m_Impl->delivered.clear();
        m_Impl->delivered.swap(m_Impl->pending);
        return std::span<const WindowEvent>(m_Impl->delivered);
    }

    bool Win32Window::HasThreadQuit() const
    {
        return m_Impl->threadQuit;
    }

    std::optional<WindowError> Win32Window::WaitForEvents(std::optional<uint32_t> timeoutMs)
    {
        return WaitForEventsWithTimeout(
            timeoutMs ? std::optional{std::chrono::milliseconds{*timeoutMs}} : std::nullopt);
    }

    std::optional<WindowError>
    Win32Window::WaitForEventsWithTimeout(std::optional<std::chrono::nanoseconds> timeout)
    {
        if (!m_Impl->pending.empty() || m_Impl->eventStorageFailed)
        {
            return {};
        }
        const auto wait = PlanEventWait(timeout);
        // The message timeout alone can oversleep by a scheduler tick on a quiet desktop.
        // Arm a one-shot relative timer without changing the system timer resolution.
        bool armed = false;
        if (m_Impl->eventTimer && wait.relativeDueTime != 0)
        {
            LARGE_INTEGER due{};
            due.QuadPart = wait.relativeDueTime;
            armed = SetWaitableTimer(m_Impl->eventTimer, &due, 0, nullptr, nullptr, FALSE) != 0;
        }
        const auto result =
            MsgWaitForMultipleObjectsEx(armed ? 1 : 0, armed ? &m_Impl->eventTimer : nullptr,
                                        wait.timeoutMs, QS_ALLINPUT, MWMO_INPUTAVAILABLE);
        if (result == WAIT_FAILED)
        {
            return LastError("MsgWaitForMultipleObjectsEx");
        }
        if (armed && result != WAIT_OBJECT_0)
        {
            CancelWaitableTimer(m_Impl->eventTimer);
        }
        return {};
    }
}
