#include <origo/core/Require.h>
#include <origo/viewer/Run.h>

#include <iostream>

int main()
try
{
    using namespace origo;
    using app::RunMode;
    constexpr const char* help[] = {"app", "--help"};
    constexpr const char* list[] = {"app", "--list-adapters"};
    constexpr const char* offscreen[] = {"app", "--offscreen-check"};
    constexpr const char* invalid[] = {"app", "--unknown"};
    for (const auto* args : {help, list, offscreen, invalid})
    {
        const auto rejected = viewer::Run(2, args, RunMode::WindowOnly);
        core::Require(rejected.exitCode == 1 && !rejected.threadQuit && !rejected.cleanupFailed &&
                          rejected.stage == "arguments" && !rejected.error.empty(),
                      "Viewer did not reject a non-window request at the entry point");

        const auto result = viewer::Run(2, help, RunMode::CommandLine);
        core::Require(result.exitCode == 0 && !result.threadQuit && !result.cleanupFailed,
                      "Command-line help did not return normally after rejection");
    }
    return 0;
}
catch (const std::exception& error)
{
    std::cerr << error.what() << '\n';
    return 1;
}
