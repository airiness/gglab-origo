#pragma once

#include <memory>
#include <system_error>

namespace origo::platform
{
    enum class ConsoleEvent
    {
        Idle,
        Character,
        UnsupportedCharacter,
        Cancel,
        End
    };

    struct ConsoleRead
    {
        ConsoleEvent event = ConsoleEvent::Idle;
        char character = 0;
    };

    // One foreground task borrows the process console. Poll never waits for a whole line.
    class ConsoleInput
    {
    public:
        ConsoleInput();
        ~ConsoleInput();
        ConsoleInput(const ConsoleInput&) = delete;
        ConsoleInput& operator=(const ConsoleInput&) = delete;

        // One-shot tasks observe interrupts without consuming the caller's stdin.
        void EnableCommands();
        [[nodiscard]] bool IsTerminal() const;
        [[nodiscard]] ConsoleRead Poll();
        [[nodiscard]] std::error_code Close() noexcept;

    private:
        struct Impl;
        std::unique_ptr<Impl> m_Impl;
    };
}
