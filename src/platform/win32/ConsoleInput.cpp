#include <origo/platform/ConsoleInput.h>

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

#include <atomic>
#include <cstdint>

namespace origo::platform
{
    namespace
    {
        // Windows invokes the handler on its own thread. Never touch task or GPU state there.
        std::atomic<uint32_t> g_Interrupts{0};

        BOOL WINAPI Interrupt(DWORD event)
        {
            if (event != CTRL_C_EVENT)
            {
                return FALSE;
            }
            g_Interrupts.fetch_add(1, std::memory_order_relaxed);
            return TRUE;
        }

        std::error_code LastError()
        {
            return {static_cast<int>(GetLastError()), std::system_category()};
        }

        ConsoleRead Character(unsigned value)
        {
            constexpr unsigned kCtrlC = 0x03;
            constexpr unsigned kCtrlD = 0x04;
            constexpr unsigned kCtrlZ = 0x1a;
            if (value == kCtrlC)
            {
                return {ConsoleEvent::Cancel};
            }
            if (value == kCtrlD || value == kCtrlZ)
            {
                return {ConsoleEvent::End};
            }
            if (value == '\n' || value == '\r' || value == '\b' || (value >= ' ' && value <= '~'))
            {
                return {ConsoleEvent::Character, static_cast<char>(value)};
            }
            return {ConsoleEvent::UnsupportedCharacter};
        }
    }

    struct ConsoleInput::Impl
    {
        const uint32_t initial = g_Interrupts.load(std::memory_order_relaxed);
        HANDLE input = INVALID_HANDLE_VALUE;
        DWORD mode = 0;
        DWORD type = FILE_TYPE_UNKNOWN;
        bool terminal = false;
        bool registered = false;
        bool commands = false;
    };

    ConsoleInput::ConsoleInput() : m_Impl(std::make_unique<Impl>())
    {
        if (!SetConsoleCtrlHandler(Interrupt, TRUE))
        {
            throw std::system_error(LastError(), "install console interrupt handler");
        }
        m_Impl->registered = true;
    }

    void ConsoleInput::EnableCommands()
    {
        auto& state = *m_Impl;
        if (state.commands)
        {
            return;
        }
        state.input = GetStdHandle(STD_INPUT_HANDLE);
        if (GetConsoleMode(state.input, &state.mode))
        {
            // Deliver physical Ctrl+C as input even when a debugger handles control signals.
            if (!SetConsoleMode(state.input, state.mode & ~ENABLE_PROCESSED_INPUT))
            {
                throw std::system_error(LastError(), "configure console input");
            }
            state.terminal = true;
        }
        else
        {
            state.type = GetFileType(state.input);
        }
        state.commands = true;
    }

    ConsoleInput::~ConsoleInput()
    {
        static_cast<void>(Close());
    }

    std::error_code ConsoleInput::Close() noexcept
    {
        auto& state = *m_Impl;
        std::error_code error;
        if (state.terminal)
        {
            if (!SetConsoleMode(state.input, state.mode))
            {
                error = LastError();
            }
            state.terminal = false;
        }
        if (state.registered)
        {
            if (!SetConsoleCtrlHandler(Interrupt, FALSE) && !error)
            {
                error = LastError();
            }
            state.registered = false;
        }
        return error;
    }

    bool ConsoleInput::IsTerminal() const
    {
        return m_Impl->terminal;
    }

    ConsoleRead ConsoleInput::Poll()
    {
        const auto& state = *m_Impl;
        if (g_Interrupts.load(std::memory_order_relaxed) != state.initial)
        {
            return {ConsoleEvent::Cancel};
        }
        if (!state.commands)
        {
            return {};
        }
        if (state.terminal)
        {
            // Consume non-key events too, otherwise an input handle can stay signaled forever.
            DWORD count = 0;
            if (!GetNumberOfConsoleInputEvents(state.input, &count))
            {
                throw std::system_error(LastError(), "inspect console input");
            }
            // Skip releases and mouse movement without adding one idle delay per record.
            constexpr DWORD kEventsPerPoll = 64;
            for (DWORD i = 0; i < count && i < kEventsPerPoll; ++i)
            {
                INPUT_RECORD record{};
                DWORD read = 0;
                if (!ReadConsoleInputW(state.input, &record, 1, &read))
                {
                    throw std::system_error(LastError(), "read console input");
                }
                if (read && record.EventType == KEY_EVENT && record.Event.KeyEvent.bKeyDown)
                {
                    // Modifier and navigation keys have no text. A redirected NUL is data.
                    const auto value = record.Event.KeyEvent.uChar.UnicodeChar;
                    if (value != 0)
                    {
                        return Character(value);
                    }
                }
            }
            return {};
        }
        // A pipe can have an incomplete line when the task is cancelled.
        if (state.type == FILE_TYPE_PIPE)
        {
            DWORD available = 0;
            if (!PeekNamedPipe(state.input, nullptr, 0, nullptr, &available, nullptr))
            {
                if (GetLastError() == ERROR_BROKEN_PIPE)
                {
                    return {ConsoleEvent::End};
                }
                throw std::system_error(LastError(), "inspect redirected input");
            }
            if (!available)
            {
                return {};
            }
        }
        else if (state.type != FILE_TYPE_DISK)
        {
            return {ConsoleEvent::End};
        }
        unsigned char value = 0;
        DWORD count = 0;
        if (!ReadFile(state.input, &value, 1, &count, nullptr))
        {
            if (GetLastError() == ERROR_BROKEN_PIPE)
            {
                return {ConsoleEvent::End};
            }
            throw std::system_error(LastError(), "read redirected input");
        }
        return count ? Character(value) : ConsoleRead{ConsoleEvent::End};
    }
}
