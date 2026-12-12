#pragma once

#include "Launch.h"

#include <functional>
#include <optional>

namespace origo::hub
{
    struct LastRun
    {
        Request request;
        app::RunResult result;
    };

    // Each call owns an entire window lifetime. No callback enters another application.
    using ShowHub = std::function<std::optional<Request>(const std::optional<LastRun>&)>;
    using Launch = std::function<app::RunResult(const Request&)>;

    int Dispatch(const ShowHub& show, const Launch& launch,
                 const std::function<bool()>& consumeQuit);
}
