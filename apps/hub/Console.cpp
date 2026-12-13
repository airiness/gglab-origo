#include "Console.h"

#include <origo/platform/ConsoleInput.h>

#include <chrono>
#include <iostream>
#include <stdexcept>
#include <thread>

namespace origo::hub
{
    namespace
    {
        using Clock = std::chrono::steady_clock;
        constexpr auto kInputPollInterval = std::chrono::milliseconds(20);
        constexpr size_t kMaxCommandLength = 80;

        void List(const Request& request)
        {
            // The enumeration instance is gone before we wait for the next command.
            const auto adapters = QueryAdapters(request.backend);
            if (!adapters.error.empty())
            {
                throw std::runtime_error(adapters.error);
            }
            const auto* selected = request.adapter ? adapters.Match(*request.adapter) : nullptr;
            if (request.adapter && !selected)
            {
                throw std::runtime_error("Adapter missing or ambiguous");
            }
            std::cout << BackendName(request.backend)
                      << " adapters: " << (selected ? 1 : adapters.entries.size()) << '\n';
            for (const auto& item : adapters.entries)
            {
                if (selected && &item != selected)
                {
                    continue;
                }
                std::cout << "  " << item.name << '\n';
                if (item.uuid)
                {
                    std::cout << "    UUID  " << rhi::FormatAdapterUuid(*item.uuid) << '\n';
                }
                if (item.luid)
                {
                    std::cout << "    LUID  " << rhi::FormatAdapterRequest(*item.luid) << '\n';
                }
                if (!item.diagnostic.empty())
                {
                    std::cout << "    " << item.diagnostic << '\n';
                }
            }
            std::cout.flush();
        }

        void Session(const Request& request, platform::ConsoleInput& input, app::RunResult& result,
                     const QuitQuery& consumeQuit)
        {
            using platform::ConsoleEvent;
            bool watching = request.choice == Choice::Watch;
            bool refresh = request.choice != Choice::Interactive;
            constexpr auto help =
                "Commands: list, watch, help, back or exit. Ctrl+C cancels the task.";
            if (!refresh)
            {
                std::cout << help << "\n> " << std::flush;
            }
            if (watching)
            {
                std::cout << "Watching adapters every " << kWatchInterval.count()
                          << " s. Ctrl+C or back to stop." << std::endl;
            }

            std::string line;
            bool invalid = false;
            auto next = Clock::now();
            for (;;)
            {
                if (consumeQuit())
                {
                    result.threadQuit = true;
                    // Do not append the dispatch log to an unfinished prompt.
                    std::cout << '\n';
                    return;
                }
                if (refresh || (watching && Clock::now() >= next))
                {
                    result.stage = "adapter query";
                    List(request);
                    next = Clock::now() + kWatchInterval;
                    refresh = false;
                    if (!watching && request.choice != Choice::List)
                    {
                        std::cout << "> " << std::flush;
                    }
                }
                result.stage = "console input";
                const auto event = input.Poll();
                if (event.event == ConsoleEvent::Cancel)
                {
                    result.cancelled = true;
                    std::cout << "\nConsole task cancelled" << std::endl;
                    return;
                }
                if (event.event == ConsoleEvent::End)
                {
                    std::cout << '\n';
                    return;
                }
                if (request.choice == Choice::List)
                {
                    return;
                }
                if (event.event == ConsoleEvent::Idle)
                {
                    std::this_thread::sleep_for(kInputPollInterval);
                    continue;
                }
                // Never execute a prefix or join words across dropped input. Discard the
                // rest of a malformed line, but keep observing cancellation and EOF.
                if (event.event == ConsoleEvent::UnsupportedCharacter)
                {
                    invalid = true;
                }
                const char ch = event.character;
                if (invalid)
                {
                    if (ch == '\r' || ch == '\n')
                    {
                        line.clear();
                        invalid = false;
                        std::cout << "\nInvalid command. Use printable ASCII up to "
                                  << kMaxCommandLength << " characters.\n> " << std::flush;
                    }
                    continue;
                }
                if (ch == '\b')
                {
                    if (!line.empty())
                    {
                        line.pop_back();
                        if (input.IsTerminal())
                        {
                            std::cout << "\b \b" << std::flush;
                        }
                    }
                    continue;
                }
                if (ch != '\r' && ch != '\n')
                {
                    if (line.size() == kMaxCommandLength)
                    {
                        invalid = true;
                    }
                    else
                    {
                        line += ch;
                        if (input.IsTerminal())
                        {
                            std::cout << ch << std::flush;
                        }
                    }
                    continue;
                }
                if (line.empty() && ch == '\n')
                {
                    continue;
                }
                std::cout << '\n';
                const auto first = line.find_first_not_of(' ');
                const auto command =
                    first == std::string::npos
                        ? std::string{}
                        : line.substr(first, line.find_last_not_of(' ') - first + 1);
                line.clear();
                if (command == "back" || command == "exit")
                {
                    return;
                }
                if (command == "list" || command == "watch")
                {
                    watching = command == "watch";
                    refresh = true;
                    continue;
                }
                std::cout << help << "\n> " << std::flush;
            }
        }
    }

    const char* ConsoleMode(Choice choice)
    {
        switch (choice)
        {
        case Choice::List:
            return "list";
        case Choice::Interactive:
            return "interactive";
        case Choice::Watch:
            return "watch";
        default:
            throw std::invalid_argument("expected a console task");
        }
    }

    Choice ParseConsoleMode(std::string_view mode)
    {
        for (const auto choice : {Choice::List, Choice::Interactive, Choice::Watch})
        {
            if (mode == ConsoleMode(choice))
            {
                return choice;
            }
        }
        throw std::invalid_argument("expected --console list|interactive|watch");
    }

    app::RunResult RunConsole(const Request& request, const QuitQuery& consumeQuit)
    {
        app::RunResult result;
        result.backend = BackendName(request.backend);
        result.stage = "console";
        try
        {
            if (!Available(request.backend))
            {
                throw std::invalid_argument("Console backend unavailable");
            }
            platform::ConsoleInput input;
            try
            {
                if (request.choice != Choice::List)
                {
                    input.EnableCommands();
                }
                Session(request, input, result, consumeQuit);
                result.exitCode = 0;
            }
            catch (const std::exception& error)
            {
                result.error = error.what();
            }
            if (const auto error = input.Close())
            {
                result.cleanupFailed = true;
                result.exitCode = 1;
                if (result.error.empty())
                {
                    result.stage = "console shutdown";
                    result.error = error.message();
                }
                std::cerr << "Console cleanup: " << error.message() << std::endl;
            }
        }
        catch (const std::exception& error)
        {
            result.error = error.what();
        }
        if (!result.error.empty())
        {
            std::cerr << "Origo Console (" << result.stage << "): " << result.error << std::endl;
        }
        return result;
    }
}
