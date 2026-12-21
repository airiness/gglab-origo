#include "../Console.h"
#include "../Dispatch.h"
#include "../Settings.h"

#include <origo/core/Require.h>

#include <chrono>
#include <fstream>
#include <iostream>
#include <iterator>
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
                request.choice = Choice::ReverseEdited;
                request.adapter = rhi::ParseAdapterRequest("luid:0011223344556677");
                request.workCapacity = 8;
                const auto shot = MakeCommand(request, true);
                const std::vector<std::string> arguments{"origo-viewer.exe",
                                                         "--backend",
                                                         name,
                                                         "--adapter",
                                                         "luid:0011223344556677",
                                                         "--courtyard-shot",
                                                         "reverse-edited",
                                                         "--geometry-work",
                                                         "detailed:8",
                                                         "--window-diagnostics"};
                Require(shot.arguments == arguments && shot.Error().empty() &&
                            shot.Preview() ==
                                viewer +
                                    " --adapter luid:0011223344556677"
                                    " --courtyard-shot reverse-edited --geometry-work detailed:8"
                                    " --window-diagnostics",
                        "wrong fixed shot arguments or preview");
                const std::string directory = "C:/Origo's lab/Debug";
                Require(
                    shot.CopyText(directory) ==
                        std::string("& 'C:/Origo''s lab/Debug/origo-viewer.exe' '--backend' '") +
                            name +
                            "' '--adapter' 'luid:0011223344556677' '--courtyard-shot'"
                            " 'reverse-edited' '--geometry-work' 'detailed:8'"
                            " '--window-diagnostics'",
                    "incorrect PowerShell quoting for Viewer");
                for (const auto choice : {Choice::List, Choice::Interactive, Choice::Watch})
                {
                    const auto mode = ConsoleMode(choice);
                    const Request task{choice, backend, request.adapter};
                    const auto command = MakeCommand(task, true);
                    const std::vector<std::string> taskArguments{
                        "origo-hub.exe",         "--backend", name, "--adapter",
                        "luid:0011223344556677", "--console", mode};
                    Require(ParseConsoleMode(mode) == choice && command.Error().empty() &&
                                command.request == task && command.arguments == taskArguments &&
                                command.Preview() ==
                                    std::string("origo-hub.exe --backend ") + name +
                                        " --adapter luid:0011223344556677 --console " + mode &&
                                command.CopyText(directory) ==
                                    std::string(
                                        "& 'C:/Origo''s lab/Debug/origo-hub.exe' '--backend' '") +
                                        name +
                                        "' '--adapter' 'luid:0011223344556677' '--console' '" +
                                        mode + "'",
                            "incorrect console task export");
                }
            }
            for (const auto* action : {"--list-adapters", "--help", "--offscreen-check"})
            {
                Require(!Command{{Choice::Courtyard}, {"test", action}}.Error().empty(),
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
            for (const auto& id : {rhi::AdapterRequest{uuid}, rhi::AdapterRequest{luid},
                                   rhi::AdapterRequest{rhi::AdapterLuid{9}}})
            {
                preferences.saved.last = Request{.adapter = id};
                preferences.saved.favorites = {preferences.saved.last};
                preferences.Save();
                const auto saved = Preferences(dir).saved;
                Require(saved == preferences.saved, "restoring a pinned request changed it");
                for (const auto& entry : {saved.last, saved.favorites.front()})
                {
                    const auto command = MakeCommand(std::get<Request>(entry));
                    const auto error = ValidateLaunch(command, adapters);
                    const auto pin = "--adapter " + rhi::FormatAdapterRequest(id);
                    Require(error.starts_with("Adapter missing or ambiguous") &&
                                command.Preview().find(pin) != std::string::npos,
                            "ambiguous or stale pin became runnable or fell back to auto");
                }
            }
            adapters.entries.resize(1);
            Require(ValidateLaunch(MakeCommand({.adapter = uuid}), adapters).empty() &&
                        ValidateLaunch(MakeCommand({}), std::nullopt).empty(),
                    "refreshing a unique pin or selecting auto did not restore launch");
        }

        std::string ReadBytes(const std::filesystem::path& path)
        {
            std::ifstream file(path, std::ios::binary);
            Require(file.good(), "settings file disappeared");
            return {std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
        }

        void CheckRetiredSettings(const std::filesystem::path& dir)
        {
            using Backend = rhi::BackendKind;
            const auto path = dir / "origo-hub.json";
            const auto pin = rhi::ParseAdapterRequest("luid:0011223344556677");
            const auto other = rhi::ParseAdapterRequest("luid:8899aabbccddeeff");
            const auto check = [&](const std::string& original, const Settings& expected)
            {
                std::ofstream(path, std::ios::binary) << original;
                Preferences loaded(dir);
                Require(!loaded.writable && loaded.warning.find("retired") != std::string::npos &&
                            loaded.saved == expected,
                        "retired selection lost its warning, device or neighboring favorites");
                // A successful launch replaces last in memory, not the protected file.
                loaded.saved.last = Request{Choice::Fixture};
                loaded.saved.favorites.clear();
                loaded.Save();
                Require(ReadBytes(path) == original && Preferences(dir).saved == expected,
                        "session changes replaced retired settings");
            };
            const std::string header = R"({"version":1, "otherAdapter":"luid:8899aabbccddeeff",)";
            for (const auto* mode : {"clear", "triangle", "menu"})
            {
                check(
                    header +
                        R"("last":{"backend":"Vulkan","adapter":"luid:0011223344556677","mode":")" +
                        mode + "\"},\"favorites\":[]}\r\n",
                    {Retired{mode, Backend::Vulkan, pin}, other, {}});
            }
            const Request camera{.choice = Choice::ReverseEdited,
                                 .backend = Backend::Vulkan,
                                 .adapter = pin,
                                 .work = WorkMode::Detailed,
                                 .workCapacity = 8};
            check(
                header +
                    R"("last":{"backend":"D3D12","mode":"console-list","adapter":"auto"},)"
                    R"("favorites":[{"backend":"Vulkan","mode":"reverse-edited",)"
                    R"("adapter":"luid:0011223344556677","geometryWork":"detailed","workCapacity":8},)"
                    R"({"backend":"D3D12","mode":"menu","adapter":"luid:8899aabbccddeeff"},)"
                    R"({"backend":"Vulkan","mode":"console-watch","adapter":"auto"}]})"
                    "\n",
                {Request{Choice::List, Backend::D3D12},
                 other,
                 {camera, Retired{"menu", Backend::D3D12, other},
                  Request{Choice::Watch, Backend::Vulkan}}});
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
            preferences.saved.last = Request{Choice::Courtyard,
                                             Backend::Vulkan,
                                             rhi::AdapterUuid{5},
                                             2.75,
                                             true,
                                             WorkMode::Detailed,
                                             0};
            preferences.saved.otherAdapter = rhi::AdapterLuid{7};
            preferences.saved.favorites = {
                Request{Choice::Fixture, Backend::D3D12},
                preferences.saved.last,
                Request{Choice::List},
                Request{Choice::Interactive},
                Request{Choice::Watch},
                Request{.choice = Choice::Overview, .work = WorkMode::Statistics}};
            preferences.Save();
            Preferences reopened(dir);
            Require(reopened.writable && reopened.warning.empty() &&
                        reopened.saved == preferences.saved,
                    "settings lost fields");
            reopened.saved.last = Request{.choice = Choice::ReverseEdited,
                                          .backend = Backend::D3D12,
                                          .adapter = rhi::AdapterLuid{3},
                                          .work = WorkMode::Detailed};
            reopened.Save();
            Require(reopened.warning.empty() && Preferences(dir).saved == reopened.saved,
                    "could not replace a previous file");
            reopened.saved.last = Request{Choice::Interactive, Backend::D3D12, rhi::AdapterLuid{3}};
            reopened.Save();
            Require(Preferences(dir).saved == reopened.saved, "could not reopen Console settings");
            CheckRestoredAdapters(dir);
            CheckRetiredSettings(dir);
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
            for (
                const auto* invalid :
                {"{", R"({"version":9})", R"({"version":1,"last":{}})",
                 R"({"version":1,"otherAdapter":"auto","favorites":[],)"
                 R"("last":{"mode":"unrecognized","adapter":"auto","backend":"Vulkan"}})",
                 R"({"version":1,"otherAdapter":"auto","favorites":[],)"
                 R"("last":{"mode":"menu","adapter":"auto","backend":"Vulkan","diagnostics":true}})",
                 R"({"version":1,"otherAdapter":"auto","favorites":[],)"
                 R"("last":{"mode":"overview","adapter":"luid:invalid","backend":"Vulkan"}})"})
            {
                std::ofstream(path) << invalid;
                Preferences ignored(dir);
                Require(!ignored.writable && !ignored.warning.empty() &&
                            ignored.saved == Settings{},
                        "bad settings accepted");
                ignored.saved.last = Request{Choice::Watch};
                ignored.Save();
                Require(ReadBytes(path) == invalid, "unsupported file overwritten");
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
                    return Request{Choice::Fixture};
                }
                Require(hubs == 4 && last && last->request.choice == Choice::Fixture &&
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

        void CheckReentry()
        {
            const auto first = Request{}.backend;
            const auto next = Available(rhi::BackendKind::D3D12) ? rhi::BackendKind::D3D12 : first;
            const std::vector<Request> sequence{
                {Choice::Courtyard, first},
                {Choice::Fixture, first},
                {.choice = Choice::ReverseEdited, .backend = next, .work = WorkMode::Detailed},
                {Choice::Courtyard, first}};
            size_t launches = 0;
            size_t hubs = 0;
            const auto show = [&](const std::optional<LastRun>& last) -> std::optional<Request>
            {
                Require(hubs++ == launches &&
                            (launches == 0 ? !last
                                           : last && last->request == sequence[launches - 1] &&
                                                 last->result.backend ==
                                                     BackendName(sequence[launches - 1].backend)),
                        "Viewer reentry lost the previous result or repeated an input");
                if (launches == sequence.size())
                {
                    return {};
                }
                return sequence[launches];
            };
            const auto launch = [&](const Request& request)
            {
                Require(launches < sequence.size() && sequence[launches] == request,
                        "Viewer reentry dispatched a stale request");
                ++launches;
                return app::RunResult{.exitCode = 0, .backend = BackendName(request.backend)};
            };
            Require(Dispatch(show, launch, [] { return false; }) == 0 &&
                        launches == sequence.size() && hubs == launches + 1,
                    "incomplete Viewer reentry sequence");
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
    CheckReentry();
    CheckStop(false, false, 1, 0); // Quit during Hub teardown.
    CheckStop(false, false, 2, 1); // Quit during target teardown.
    CheckStop(true, false, 0, 1);
    CheckStop(false, true, 0, 1);
    CheckStop(true, true, 0,
              1); // Preserve the target error when quit and cleanup failure coincide.
    return 0;
}
catch (const std::exception& error)
{
    std::cerr << error.what() << '\n';
    return 1;
}
