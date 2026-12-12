#pragma once

#include <origo/app/Run.h>

#include <functional>
#include <optional>

namespace origo::hub
{
    enum class Choice
    {
        Courtyard,
        Clear
    };

    struct LastRun
    {
        Choice choice;
        app::RunResult result;
    };

    // Each call owns an entire window lifetime. No callback enters another application.
    using ShowHub = std::function<std::optional<Choice>(const std::optional<LastRun>&)>;
    using Launch = std::function<app::RunResult(Choice)>;

    int Dispatch(const ShowHub& show, const Launch& launch,
                 const std::function<bool()>& consumeQuit);
}
