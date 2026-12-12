#pragma once

#include "Dispatch.h"

namespace origo::hub
{
    [[nodiscard]] std::optional<Choice> DrawHub(const char* backend, const char* adapter,
                                                const std::optional<LastRun>& last);
}
