#pragma once

#include "Launch.h"

#include <chrono>
#include <string_view>

namespace origo::hub
{
    inline constexpr auto kWatchInterval = std::chrono::seconds(2);

    [[nodiscard]] const char* ConsoleMode(Choice choice);
    [[nodiscard]] Choice ParseConsoleMode(std::string_view mode);
    [[nodiscard]] app::RunResult RunConsole(const Request& request, const QuitQuery& consumeQuit);
}
