#include <origo/core/Require.h>
#include <origo/viewer/Run.h>

#include <iostream>
#include <span>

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
    const auto checkPacing = [](std::span<const char* const> args, bool valid)
    {
        const auto count = static_cast<int>(args.size());
        core::Require(viewer::ValidateWindow(count, args.data()).empty() == valid,
                      "Unexpected Viewer window pacing validation");
        if (!valid)
        {
            for (const auto mode : {RunMode::CommandLine, RunMode::WindowOnly})
            {
                const auto result = viewer::Run(count, args.data(), mode);
                core::Require(result.exitCode == 1 && result.stage == "arguments" &&
                                  !result.error.empty(),
                              "Invalid window pacing reached device setup");
            }
        }
    };
    constexpr const char* defaults[] = {"app"};
    constexpr const char* fixed[] = {"app", "--window-fps", "30", "--raster-fixture"};
    constexpr const char* free[] = {"app", "--courtyard-shot", "overview", "--window-fps",
                                    "uncapped"};
    constexpr const char* missing[] = {"app", "--window-fps"};
    constexpr const char* repeated[] = {"app", "--window-fps", "60", "--window-fps", "uncapped"};
    constexpr const char* combined[] = {"app", "--offscreen-check", "--window-fps", "60"};
    checkPacing(defaults, true);
    checkPacing(fixed, true);
    checkPacing(free, true);
    checkPacing(missing, false);
    checkPacing(repeated, false);
    checkPacing(combined, false);
    for (const auto* rate : {"", "0", "-1", "1.5", "60hz", "4294967295", "4294967296"})
    {
        const char* args[] = {"app", "--window-fps", rate};
        checkPacing(args, false);
    }
    return 0;
}
catch (const std::exception& error)
{
    std::cerr << error.what() << '\n';
    return 1;
}
