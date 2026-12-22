#include <origo/core/Require.h>
#include <origo/viewer/Run.h>

#include <initializer_list>
#include <iostream>

namespace
{
    void Check(std::initializer_list<const char*> args, bool valid)
    {
        using namespace origo;
        const auto count = static_cast<int>(args.size());
        core::Require(viewer::ValidateWindow(count, args.begin()).empty() == valid,
                      "Unexpected Viewer window argument validation");
        if (!valid)
        {
            for (const auto mode : {app::RunMode::CommandLine, app::RunMode::WindowOnly})
            {
                const auto result = viewer::Run(count, args.begin(), mode);
                core::Require(result.exitCode == 1 && result.stage == "arguments" &&
                                  !result.error.empty(),
                              "Invalid window arguments reached device setup");
            }
        }
    }
}

int main()
try
{
    Check({"viewer"}, true);
    Check({"viewer", "--window-fps", "30", "--raster-fixture"}, true);
    Check({"viewer", "--courtyard-shot", "overview", "--window-fps", "uncapped"}, true);
    Check({"viewer", "--window-fps"}, false);
    Check({"viewer", "--window-fps", "60", "--window-fps", "uncapped"}, false);
    Check({"viewer", "--window-fps", "60", "--window-fps", "60"}, false);
    Check({"viewer", "--offscreen-check", "--window-fps", "60"}, false);
    Check({"viewer", "--window-fps", "uncapped", "--world-check"}, false);
    for (const auto* rate : {"", "0", "-1", "1.5", "60hz", "4294967295", "4294967296"})
    {
        Check({"viewer", "--window-fps", rate}, false);
    }
    return 0;
}
catch (const std::exception& error)
{
    std::cerr << error.what() << '\n';
    return 1;
}
