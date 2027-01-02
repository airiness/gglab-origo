#include <origo/app/ExecutionRun.h>
#include <origo/app/Run.h>

#include <origo/core/Require.h>

#include <iostream>

int main()
try
{
    using namespace origo;
    const auto first = app::NewExecutionRun();
    const app::RunResult result;
    core::Require(result.exitCode != 0 && !result.threadQuit && !result.cleanupFailed &&
                      !result.cancelled && result.stage == "arguments" && result.error.empty(),
                  "A new run must start with an unsuccessful argument result");
    const auto second = app::NewExecutionRun();
    core::Require(first && second && first != second,
                  "Execution identities must be nonzero and distinct");
    return 0;
}
catch (const std::exception& error)
{
    std::cerr << error.what() << '\n';
    return 1;
}
