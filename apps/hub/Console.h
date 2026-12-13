#pragma once

#include "Launch.h"

#include <string_view>

namespace origo::hub
{
    [[nodiscard]] const char* ConsoleMode(Choice choice);
    [[nodiscard]] Choice ParseConsoleMode(std::string_view mode);
    [[nodiscard]] app::RunResult RunConsole(const Request& request);
}
