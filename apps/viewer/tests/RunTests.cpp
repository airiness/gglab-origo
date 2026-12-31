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
    // Validate offscreen actions up to the host boundary without creating an instance.
    const auto checkShot =
        [](std::initializer_list<const char*> arguments, std::string_view expected)
    {
        const auto result =
            viewer::ValidateWindow(static_cast<int>(arguments.size()), arguments.begin());
        core::Require(result == expected, "Unexpected offscreen validation: " + result);
    };
    constexpr auto windowOnly = "expected a Viewer window action";
    checkShot({"viewer", "--courtyard-shot", "overview", "--capture-offscreen", "shot.ppm",
               "--scene-producer", "mesh"},
              windowOnly);
    checkShot({"viewer", "--courtyard-shot", "reverse", "--capture-offscreen", "shot.ppm",
               "--mesh-capacity", "0", "--scene-producer", "mesh"},
              windowOnly);
    checkShot({"viewer", "--courtyard-shot", "overview", "--capture-offscreen", "shot.ppm",
               "--scene-producer", "mesh", "--mesh-capacity", "8"},
              "Repeat capture requires full or zero Mesh capacity");
    checkShot({"viewer", "--courtyard-shot", "overview", "--benchmark-offscreen", "2", "2", "1080",
               "--scene-producer", "mesh", "--mesh-capacity", "8", "--geometry-work", "8"},
              windowOnly);
    checkShot({"viewer", "--courtyard-shot", "overview", "--capture-offscreen", "shot.ppm",
               "--geometry-work", "detailed:auto", "--export-detailed", "work"},
              windowOnly);
    checkShot({"viewer", "--courtyard-shot", "overview", "--capture-offscreen", "shot.ppm",
               "--geometry-work", "detailed:auto", "--export-detailed", "work", "--scene-producer",
               "mesh"},
              "--export-detailed requires a lit Direct courtyard shot");
    checkShot({"viewer", "--courtyard-shot", "overview", "--capture-offscreen", "shot.ppm",
               "--geometry-work", "detailed:auto", "--export-detailed", "work",
               "--directional-light", "off"},
              "--export-detailed requires a lit Direct courtyard shot");
    return 0;
}
catch (const std::exception& error)
{
    std::cerr << error.what() << '\n';
    return 1;
}
