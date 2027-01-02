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
    Check({"viewer", "--scene-producer", "direct", "--directional-light", "off"}, true);
    Check({"viewer", "--directional-light", "on", "--geometry-work", "0"}, true);
    Check({"viewer", "--scene-producer", "mesh"}, true);
    Check({"viewer", "--scene-producer", "mesh", "--geometry-work", "auto"}, true);
    Check({"viewer", "--geometry-work", "detailed:25", "--scene-producer", "mesh",
           "--courtyard-shot", "overview", "--directional-light", "off"},
          true);
    Check({"viewer", "--scene-producer"}, false);
    Check({"viewer", "--scene-producer", "auto"}, false);
    Check({"viewer", "--scene-producer", "mesh", "--scene-producer", "direct"}, false);
    Check({"viewer", "--directional-light", "off", "--directional-light", "on"}, false);
    Check({"viewer", "--directional-light", "auto"}, false);
    Check({"viewer", "--directional-light", "on", "--scene-producer", "mesh"}, false);
    Check({"viewer", "--scene-producer", "mesh", "--directional-light", "on"}, false);
    Check({"viewer", "--scene-producer", "mesh", "--geometry-work", "0"}, false);
    Check({"viewer", "--mesh-capacity", "0", "--geometry-work", "0", "--scene-producer", "mesh"},
          true);
    Check({"viewer", "--mesh-capacity", "8", "--scene-producer", "mesh"}, true);
    Check({"viewer", "--mesh-capacity", "8", "--geometry-work", "auto", "--scene-producer", "mesh"},
          false);
    Check({"viewer", "--mesh-capacity", "0"}, false);
    Check({"viewer", "--mesh-capacity", "26", "--scene-producer", "mesh"}, false);
    Check({"viewer", "--mesh-capacity", "0", "--mesh-capacity", "1", "--scene-producer", "mesh"},
          false);
    Check({"viewer", "--geometry-work", "detailed:24", "--scene-producer", "mesh"}, false);
    Check({"viewer", "--scene-producer", "mesh", "--measure-display", "hidden"}, false);
    Check({"viewer", "--directional-light", "off", "--measure-display", "hidden"}, false);
    Check({"viewer", "--scene-producer", "mesh", "--capture-submissions"}, false);
    for (const auto* other :
         {"--raster-fixture", "--world-check", "--offscreen-check", "--list-adapters", "--help"})
    {
        Check({"viewer", other, "--scene-producer", "mesh"}, false);
    }
    Check({"viewer", "--capture-submissions"}, ORIGO_VIEWER_CAPTURE);
    Check({"viewer", "--capture-live"}, false);
    Check({"viewer", "--capture-submissions", "--capture-live"}, ORIGO_VIEWER_LIVE);
    Check({"viewer", "--capture-submissions", "--capture-live", "--capture-live-export"},
          ORIGO_VIEWER_LIVE && ORIGO_VIEWER_CAPTURE_IO);
    Check({"viewer", "--capture-submissions", "--capture-live-export"}, false);
    Check({"viewer", "--capture-submissions", "--capture-live", "--capture-live-export",
           "--capture-live-export"},
          false);
    Check({"viewer", "--capture-submissions", "--capture-live", "--capture-live-work",
           "--capture-work-ready", "--geometry-work", "auto"},
          ORIGO_VIEWER_LIVE);
    Check({"viewer", "--capture-submissions", "--capture-live", "--capture-live-work",
           "--geometry-work", "auto"},
          false);
    Check({"viewer", "--capture-submissions", "--capture-live-work", "--capture-work-ready",
           "--geometry-work", "auto"},
          false);
    Check({"viewer", "--capture-submissions", "--capture-live", "--capture-live-work",
           "--capture-live-work", "--capture-work-ready", "--geometry-work", "auto"},
          false);
    Check({"viewer", "--capture-submissions", "--capture-live", "--capture-live"}, false);
    Check({"viewer", "--capture-submissions", "--capture-live", "--offscreen-check"}, false);
    Check({"viewer", "--capture-submissions", "--capture-live", "--measure-display", "hidden"},
          false);
    Check({"viewer", "--capture-submissions", "--geometry-work", "auto", "--capture-work-ready"},
          ORIGO_VIEWER_CAPTURE);
    Check({"viewer", "--geometry-work", "auto", "--capture-work-ready"}, false);
    Check({"viewer", "--capture-submissions", "--capture-work-ready"}, false);
    Check({"viewer", "--capture-submissions", "--geometry-work", "detailed:8",
           "--capture-work-ready"},
          false);
    Check(
        {"viewer", "--capture-submissions", "--geometry-work", "auto", "--capture-work-once", "2"},
        ORIGO_VIEWER_CAPTURE);
    Check({"viewer", "--geometry-work", "auto", "--capture-work-once", "2"}, false);
    Check({"viewer", "--capture-submissions", "--capture-work-once", "2"}, false);
    for (const auto* attempt : {"0", "-1", "bad", "18446744073709551616"})
    {
        Check({"viewer", "--capture-submissions", "--geometry-work", "auto", "--capture-work-once",
               attempt},
              false);
    }
    Check({"viewer", "--capture-submissions", "--geometry-work", "detailed:auto",
           "--capture-work-once", "2"},
          false);
    Check({"viewer", "--capture-submissions", "--geometry-work", "auto", "--capture-work-once", "2",
           "--capture-work-once", "3"},
          false);
    Check({"viewer", "--capture-submissions", "--offscreen-check"}, false);
    Check({"viewer", "--capture-submissions", "--measure-display", "hidden"}, false);
    Check({"viewer", "--window-fps", "30", "--raster-fixture"}, true);
    Check({"viewer", "--courtyard-shot", "overview", "--window-fps", "uncapped"}, true);
    for (const auto* vsync : {"on", "off"})
    {
        Check({"viewer", "--vsync", vsync}, true);
        Check({"viewer", "--window-fps", "60", "--vsync", vsync, "--courtyard"}, true);
        Check({"viewer", "--vsync", vsync, "--window-fps", "uncapped", "--raster-fixture"}, true);
        Check({"viewer", "--courtyard-shot", "overview", "--vsync", vsync}, true);
        Check({"viewer", "--vsync", vsync, "--vsync", vsync}, false);
        Check({"viewer", "--measure-display", "hidden", "--vsync", vsync}, ORIGO_VIEWER_PROFILING);
        Check({"viewer", "--vsync", vsync, "--measure-display", "compact", "--raster-fixture"},
              false);
        for (const auto* action :
             {"--help", "--list-adapters", "--offscreen-check", "--world-check"})
        {
            Check({"viewer", action, "--vsync", vsync}, false);
            Check({"viewer", "--vsync", vsync, action}, false);
        }
        Check({"viewer", "--vsync", vsync, "--profile-offscreen", "off"}, false);
        Check({"viewer", "--courtyard-shot", "overview", "--capture-offscreen", "out.ppm",
               "--vsync", vsync},
              false);
        Check({"viewer", "--vsync", vsync, "--benchmark-offscreen", "2", "1", "1080",
               "--courtyard-shot", "overview"},
              false);
        Check({"viewer", "--courtyard-shot", "overview", "--benchmark-profile", "graph", "2", "1",
               "1080", "--vsync", vsync},
              false);
        Check({"viewer", "--vsync", vsync, "--courtyard-shot", "overview", "--measure-offscreen",
               "cpu", "2", "1", "1080", "out.json"},
              false);
    }
    Check({"viewer", "--vsync"}, false);
    Check({"viewer", "--vsync", "on", "--vsync", "off"}, false);
    Check({"viewer", "--vsync", "off", "--vsync", "on"}, false);
    for (const auto* value : {"", "0", "1", "auto", "ON", "Off", "false", "--courtyard"})
    {
        Check({"viewer", "--vsync", value}, false);
    }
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
