#include <origo/core/Require.h>
#include <origo/sandbox/Run.h>
#include <origo/viewer/Run.h>

#include <iostream>

int main()
try
{
    using namespace origo;
    using app::RunMode;
    constexpr const char* help[] = {"app", "--help"};
    constexpr const char* list[] = {"app", "--list-adapters"};
    constexpr const char* invalid[] = {"app", "--unknown"};
    for (const auto* args : {help, list, invalid})
    {
        const auto viewerResult = viewer::Run(2, args, RunMode::WindowOnly);
        core::Require(viewerResult.exitCode == 1 && !viewerResult.threadQuit,
                      "Viewer did not reject a non-window request");
        const auto sandboxResult = sandbox::Run(2, args, RunMode::WindowOnly);
        core::Require(sandboxResult.exitCode == 2 && !sandboxResult.threadQuit,
                      "Sandbox did not reject a non-window request");
    }

    // A rejected launch must not affect either application's next invocation.
    const auto sandboxHelp = sandbox::Run(2, help, RunMode::CommandLine);
    const auto viewerHelp = viewer::Run(2, help, RunMode::CommandLine);
    core::Require(sandboxHelp.exitCode == 0 && !sandboxHelp.threadQuit &&
                      viewerHelp.exitCode == 0 && !viewerHelp.threadQuit,
                  "command-line help did not return normally");
    return 0;
}
catch (const std::exception& error)
{
    std::cerr << error.what() << '\n';
    return 1;
}
