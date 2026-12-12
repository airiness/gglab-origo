#include "../Dispatch.h"

#include <origo/core/Require.h>

#include <iostream>
#include <stdexcept>

namespace origo::hub
{
    namespace
    {
        using core::Require;

        void CheckRecovery()
        {
            int hubs = 0;
            int launches = 0;
            const auto show = [&](const std::optional<LastRun>& last) -> std::optional<Choice>
            {
                ++hubs;
                if (hubs == 1)
                {
                    Require(!last, "the first Hub has no previous result");
                    return Choice::Courtyard;
                }
                if (hubs == 2)
                {
                    Require(last && last->choice == Choice::Courtyard &&
                                last->result.error == "missing shader",
                            "the failure must survive destruction of the application");
                    return Choice::Clear;
                }
                Require(hubs == 3 && last && last->choice == Choice::Clear &&
                            !last->result.exitCode,
                        "the next Hub must show the latest result");
                return {};
            };
            const auto launch = [&](Choice choice)
            {
                Require(++launches == hubs, "duplicate dispatch");
                app::RunResult result;
                if (choice == Choice::Courtyard)
                {
                    result.error = "missing shader";
                }
                else
                {
                    result.exitCode = 0;
                }
                return result;
            };
            Require(Dispatch(show, launch, [] { return false; }) == 0 && launches == 2,
                    "recoverable failure did not allow a second choice");
        }

        void CheckStop(bool consumed, bool cleanupFailed, int quitAfter, int expectedLaunches)
        {
            int checks = 0;
            int hubs = 0;
            int launches = 0;
            const auto show = [&](const std::optional<LastRun>&)
            {
                Require(++hubs == 1, "unexpected Hub reentry");
                return Choice::Courtyard;
            };
            const auto launch = [&](Choice)
            {
                ++launches;
                app::RunResult result;
                result.exitCode = consumed ? 7 : 0;
                result.threadQuit = consumed;
                result.cleanupFailed = cleanupFailed;
                return result;
            };
            const int exitCode = Dispatch(show, launch, [&] { return ++checks == quitAfter; });
            Require(launches == expectedLaunches && exitCode == (consumed        ? 7
                                                                 : cleanupFailed ? 1
                                                                                 : 0),
                    "dispatch ignored quit, cleanup failure or the original error");
        }
    }
}

int main()
try
{
    using namespace origo::hub;
    CheckRecovery();
    CheckStop(false, false, 1, 0); // Quit during Hub teardown.
    CheckStop(false, false, 2, 1); // Quit during target teardown.
    CheckStop(true, false, 0, 1);
    CheckStop(false, true, 0, 1);
    return 0;
}
catch (const std::exception& error)
{
    std::cerr << error.what() << '\n';
    return 1;
}
