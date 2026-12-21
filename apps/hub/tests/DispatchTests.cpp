#include "../Console.h"
#include "../Dispatch.h"
#include "../Settings.h"

#include <origo/core/Require.h>

#include <chrono>
#include <fstream>
#include <iostream>
#include <limits>
#include <stdexcept>

namespace origo::hub
{
    namespace
    {
        using core::Require;

        void CheckCommands()
        {
            using Backend = rhi::BackendKind;
            for (const auto backend : {Backend::Vulkan, Backend::D3D12})
            {
                if (!Available(backend))
                {
                    continue;
                }
                const auto name = backend == Backend::Vulkan ? "vulkan" : "d3d12";
                const std::string viewer = std::string("origo-viewer.exe --backend ") + name;
                const std::string sandbox = std::string("origo-sandbox.exe --backend ") + name;
                Request request{Choice::Courtyard, backend};
                const auto check = [&](Choice choice, const std::string& expected)
                {
                    request.choice = choice;
                    const auto command = MakeCommand(request);
                    Require(command.Preview() == expected && command.Error().empty(), expected);
                };
                check(Choice::Courtyard, viewer + " --courtyard");
                request.animationTime = 2.5;
                check(Choice::Courtyard, viewer + " --courtyard --animation-time 2.5");
                request.animationTime = -1;
                Require(!MakeCommand(request).Error().empty(), "negative time accepted");
                request.animationTime = std::numeric_limits<double>::infinity();
                Require(!MakeCommand(request).Error().empty(), "non-finite time accepted");
                check(Choice::Overview, viewer + " --courtyard-shot overview");
                check(Choice::Reverse, viewer + " --courtyard-shot reverse");
                check(Choice::ReverseEdited, viewer + " --courtyard-shot reverse-edited");
                request.diagnostics = true;
                check(Choice::Fixture, viewer + " --raster-fixture --window-diagnostics");
                request.work = WorkMode::Statistics;
                check(Choice::Fixture, viewer + " --raster-fixture --geometry-work auto"
                                                " --window-diagnostics");
                request.workCapacity = 0;
                check(Choice::Overview, viewer + " --courtyard-shot overview --geometry-work 0"
                                                 " --window-diagnostics");
                request.work = WorkMode::Detailed;
                request.workCapacity = 8;
                check(Choice::Reverse, viewer +
                                           " --courtyard-shot reverse --geometry-work detailed:8"
                                           " --window-diagnostics");
                request.choice = Choice::Fixture;
                Require(MakeCommand(request).Error().find("limit of 4") != std::string::npos,
                        "Switching to the fixture accepted a courtyard-only capacity");
                request.workCapacity = 4;
                check(Choice::Fixture, viewer + " --raster-fixture --geometry-work detailed:4"
                                                " --window-diagnostics");
                request.animationTime = 0;
                request.choice = Choice::Courtyard;
                request.workCapacity = 26;
                Require(MakeCommand(request).Error().find("limit of 25") != std::string::npos,
                        "Oversized courtyard request accepted");
                request.workCapacity.reset();
                check(Choice::Courtyard, viewer +
                                             " --courtyard --animation-time 0"
                                             " --geometry-work detailed:auto --window-diagnostics");
                check(Choice::Clear, sandbox);
                request.choice = Choice::Triangle;
                Require(MakeCommand(request).Preview() == sandbox + " --draw-triangle",
                        "triangle arguments");
                request.choice = Choice::Menu;
                const auto menu = MakeCommand(request);
                Require(menu.Preview() == sandbox + " --graph-overlay", "menu arguments");
                Require(menu.Error().empty() == bool(ORIGO_HUB_TEST_OVERLAY),
                        "incorrect menu availability");
                request.adapter = rhi::ParseAdapterRequest("luid:0011223344556677");
                check(Choice::Clear, sandbox + " --adapter luid:0011223344556677");
                const auto copy = MakeCommand(request).CopyText("C:/Origo's lab/Debug");
                Require(copy == std::string(
                                    "& 'C:/Origo''s lab/Debug/origo-sandbox.exe' '--backend' '") +
                                    name + "' '--adapter' 'luid:0011223344556677'",
                        "incorrect PowerShell quoting");
                for (const auto choice : {Choice::List, Choice::Interactive, Choice::Watch})
                {
                    const auto mode = ConsoleMode(choice);
                    const Request task{choice, backend, request.adapter};
                    const auto command = MakeCommand(task, true);
                    Require(ParseConsoleMode(mode) == choice && command.Error().empty() &&
                                command.Preview() ==
                                    std::string("origo-hub.exe --backend ") + name +
                                        " --adapter luid:0011223344556677 --console " + mode,
                            "incorrect console task export");
                }
            }
            for (const auto* action : {"--list-adapters", "--help", "--offscreen-check"})
            {
                Require(!Command{{Choice::Courtyard}, {"test", action}}.Error().empty() &&
                            !Command{{Choice::Clear}, {"test", action}}.Error().empty(),
                        "accepted a non-window command");
            }
        }

        void CheckAdapters()
        {
            const rhi::AdapterUuid uuid{1};
            const rhi::AdapterLuid luid{2};
            Adapters list;
            list.entries.push_back({"GPU", uuid, luid});
            Require(list.Identity(list.entries[0]) == rhi::AdapterRequest(uuid),
                    "expected persistent UUID");
            list.entries.push_back({"GPU", uuid, rhi::AdapterLuid{3}});
            Require(!list.Match(uuid) &&
                        list.Identity(list.entries[0]) == rhi::AdapterRequest(luid),
                    "ambiguous UUID should require a distinct LUID");
            list.entries.push_back({"GPU", {}, luid});
            Require(!list.Match(luid) && !list.Identity(list.entries[0]) &&
                        !list.Match(rhi::AdapterLuid{9}),
                    "ambiguous or stale identity was silently accepted");
        }

        void CheckRestoredAdapters(const std::filesystem::path& dir)
        {
            const rhi::AdapterUuid uuid{5};
            const rhi::AdapterLuid luid{7};
            Adapters adapters;
            adapters.entries = {{"GPU", uuid, luid},
                                {"GPU", uuid, rhi::AdapterLuid{8}},
                                {"GPU", {}, luid, "missing feature"}};
            Preferences preferences(dir);
            preferences.saved.last = {};
            for (const auto& id : {rhi::AdapterRequest{uuid}, rhi::AdapterRequest{luid},
                                   rhi::AdapterRequest{rhi::AdapterLuid{9}}})
            {
                preferences.saved.last.adapter = id;
                preferences.saved.favorites = {preferences.saved.last};
                preferences.Save();
                const auto saved = Preferences(dir).saved;
                Require(saved == preferences.saved, "restoring a pinned request changed it");
                for (const auto& request : {saved.last, saved.favorites.front()})
                {
                    const auto command = MakeCommand(request);
                    const auto error = ValidateLaunch(command, adapters);
                    const auto pin = "--adapter " + rhi::FormatAdapterRequest(id);
                    Require(error.starts_with("Adapter missing or ambiguous") &&
                                command.Preview().find(pin) != std::string::npos,
                            "ambiguous or stale pin became runnable or fell back to auto");
                }
            }
            adapters.entries.resize(1);
            preferences.saved.last.adapter = uuid;
            Require(ValidateLaunch(MakeCommand(preferences.saved.last), adapters).empty() &&
                        ValidateLaunch(MakeCommand({}), std::nullopt).empty(),
                    "refreshing a unique pin or selecting auto did not restore launch");
        }

        void CheckSettings()
        {
            using Backend = rhi::BackendKind;
            const auto dir =
                std::filesystem::current_path() /
                ("Hub's test " +
                 std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
            Require(std::filesystem::create_directory(dir), "could not create a test directory");
            const auto path = dir / "origo-hub.json";
            Preferences preferences(dir);
            Require(preferences.warning.empty() && preferences.saved == Settings{},
                    "invalid first launch");
            preferences.saved.last = {Choice::Courtyard, Backend::Vulkan, rhi::AdapterUuid{5}, 2.75,
                                      true};
            preferences.saved.last.work = WorkMode::Detailed;
            preferences.saved.last.workCapacity = 0;
            preferences.saved.otherAdapter = rhi::AdapterLuid{7};
            preferences.saved.favorites = {{Choice::Menu, Backend::D3D12},
                                           preferences.saved.last,
                                           {Choice::List},
                                           {Choice::Interactive},
                                           {Choice::Watch}};
            preferences.saved.favorites.push_back(
                {.choice = Choice::Overview, .work = WorkMode::Statistics});
            preferences.Save();
            Require(Preferences(dir).saved == preferences.saved, "settings lost fields");
            preferences.saved.last = {Choice::ReverseEdited, Backend::D3D12, rhi::AdapterLuid{3}};
            preferences.saved.last.work = WorkMode::Detailed;
            preferences.Save();
            Require(preferences.warning.empty() && Preferences(dir).saved == preferences.saved,
                    "could not replace a previous file");
            CheckRestoredAdapters(dir);
            for (const auto* option : {R"("geometryWork":"other")", R"("workCapacity":0)",
                                       R"("geometryWork":"detailed","workCapacity":-1)",
                                       R"("geometryWork":"statistics","workCapacity":4294967296)"})
            {
                std::ofstream(path)
                    << R"({"version":1,"otherAdapter":"auto","favorites":[],)"
                    << R"("last":{"mode":"overview","adapter":"auto","backend":"Vulkan",)" << option
                    << "}}";
                Preferences ignored(dir);
                Require(!ignored.warning.empty() && !ignored.writable,
                        "bad geometry work settings accepted");
            }
            for (const auto* invalid :
                 {"{", R"({"version":9})", R"({"version":1,"last":{}})",
                  R"({"version":1,"otherAdapter":"auto","favorites":[],)"
                  R"("last":{"mode":"overview","adapter":"luid:invalid","backend":"Vulkan"}})"})
            {
                std::ofstream(path) << invalid;
                Preferences ignored(dir);
                Require(!ignored.warning.empty() && ignored.saved == Settings{},
                        "bad settings accepted");
                ignored.Save();
                std::string original;
                std::ifstream(path) >> original;
                Require(original == invalid, "unsupported file overwritten");
            }
            std::filesystem::remove(path);
            std::filesystem::remove(dir);
            preferences.Save();
            Require(!preferences.warning.empty(), "file write failure was silent");
        }

        void CheckRecovery()
        {
            int hubs = 0;
            int launches = 0;
            const auto show = [&](const std::optional<LastRun>& last) -> std::optional<Request>
            {
                ++hubs;
                if (hubs == 1)
                {
                    Require(!last, "the first Hub has no previous result");
                    return Request{Choice::Courtyard};
                }
                if (hubs == 2)
                {
                    Require(last && last->request.choice == Choice::Courtyard &&
                                last->result.error == "missing shader",
                            "the failure must survive destruction of the application");
                    return Request{Choice::Watch};
                }
                if (hubs == 3)
                {
                    Require(last && last->request.choice == Choice::Watch &&
                                last->result.cancelled && !last->result.exitCode,
                            "lost task cancellation");
                    return Request{Choice::Clear};
                }
                Require(hubs == 4 && last && last->request.choice == Choice::Clear &&
                            !last->result.cancelled && !last->result.exitCode,
                        "the next Hub must show the latest result");
                return {};
            };
            const auto launch = [&](const Request& request)
            {
                Require(++launches == hubs, "duplicate dispatch");
                app::RunResult result;
                if (request.choice == Choice::Courtyard)
                {
                    result.error = "missing shader";
                }
                else
                {
                    result.cancelled = request.choice == Choice::Watch;
                    result.exitCode = 0;
                }
                return result;
            };
            Require(Dispatch(show, launch, [] { return false; }) == 0 && launches == 3,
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
                return Request{Choice::Courtyard};
            };
            const auto launch = [&](const Request&)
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
    CheckCommands();
    CheckAdapters();
    CheckSettings();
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
