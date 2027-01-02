from pathlib import Path
import shutil
import subprocess
from tempfile import TemporaryDirectory
import unittest

from tools.check_module_boundaries import MODULES, ROOT, check_includes


class TestHeaderBoundaries(unittest.TestCase):
    @unittest.skipUnless(shutil.which("cmake"), "Requires CMake")
    def test_configured_links(self):
        cases = (
            ("origo-app-entry-tests", "$<LINK_ONLY:origo::app_entry>", True),
            ("origo-app-entry-tests", "$<LINK_ONLY:origo-viewer-runtime>", False),
            ("origo-render-geometry-tests", "$<LINK_ONLY:origo::geometry>", True),
            ("origo-render-geometry-tests", "$<LINK_ONLY:origo::render>", True),
            ("origo-render-geometry-tests", "$<LINK_ONLY:origo-viewer-runtime>", False),
            ("origo_geometry", "origo::math", True),
            ("origo_geometry", "origo::render", False),
            ("origo-foundry-simulation", "origo::math", True),
            ("origo-foundry-simulation", "origo::geometry", False),
            ("origo-foundry-replay", "$<LINK_ONLY:origo::geometry>", True),
            ("origo-foundry-replay", "$<LINK_ONLY:origo::rhi>", False),
            ("origo_capture", "origo::rhi", False),
            ("origo_capture", "origo::profiling", False),
            ("origo_graph_capture", "origo::capture", True),
            ("origo_graph_capture", "origo::rendergraph", True),
            ("origo_graph_capture", "origo::profiling", False),
            ("origo_profile_projection", "origo::capture", True),
            ("origo_profile_projection", "origo::profiling", True),
            ("origo_profile_projection", "origo::rendergraph", False),
            ("origo_capture_io", "origo::rhi", False),
            ("origo_capture_io", "$<LINK_ONLY:origo::profiling>", False),
            ("origo_capture_io", "nlohmann_json", False),
            ("origo_capture_io", "$<LINK_ONLY:nlohmann_json>", True),
            ("origo_rendergraph", "origo::profiling_api", True),
            ("origo_rendergraph", "origo::profiling", False),
            ("origo_rendergraph", "$<LINK_ONLY:origo::profiling>", False),
            ("origo_rhi", "origo::profiling_api", False),
            ("origo_profiling", "origo_rendergraph", False),
            ("origo_render", "origo_rendergraph", False),
            ("origo_render", "$<LINK_ONLY:origo_rendergraph>", True),
            ("origo_platform", "origo::core", True),
            ("origo_platform", "$<LINK_ONLY:user32>", True),
            ("origo_platform", "origo::rhi", False),
            ("origo_platform", "origo_imgui", False),
            ("origo_platform", "$<LINK_ONLY:origo::app_input>", False),
            ("origo_platform", "origo::imgui_input", False),
            ("origo_app_input", "origo::platform", True),
            ("origo_app_input", "origo_imgui", True),
            ("origo_app_input", "origo_imgui_renderer", False),
            ("origo_app_input", "$<LINK_ONLY:origo::rhi>", False),
            ("origo_app_imgui", "origo::imgui_input", True),
            ("origo_app_imgui", "origo::app_input", True),
            ("origo_app", "origo::imgui_input", False),
            ("origo_app_pacing", "origo::rhi", False),
            ("origo_app_entry", "origo::core", True),
            ("origo_app_entry", "origo::rendergraph", False),
            ("origo_app", "origo::platform", True),
            ("origo_app", "origo::rhi", True),
            ("origo_app", "origo::app_pacing", True),
            ("origo_app", "origo::rendergraph", False),
            ("origo_app", "$<LINK_ONLY:origo_window_submission>", False),
            ("origo_app", "origo_app_imgui", False),
            ("origo_window_submission", "origo::rendergraph", True),
            ("origo_window_submission", "origo::rhi", True),
            ("origo_window_submission", "origo_app", False),
            ("origo_window_submission", "$<LINK_ONLY:origo_app_imgui>", False),
            ("origo_window_submission", "origo_imgui_renderer", False),
            ("origo_window_submission", "origo_rhi_test_support", False),
            ("origo_graph_profile", "origo::capture", False),
            ("origo_measurement_report", "origo::rendergraph", False),
            ("origo_app_pacing", "$<LINK_ONLY:origo::profiling>", False),
            ("origo-viewer-shared", "origo_render_session", True),
            ("origo-viewer-shared", "$<LINK_ONLY:origo_geometry>", True),
            ("origo-viewer-shared", "origo_geometry", False),
            ("origo-viewer-shared", "$<LINK_ONLY:origo_app_entry>", False),
            ("origo-viewer-shared", "$<LINK_ONLY:origo_profiler_panel>", False),
            ("origo-viewer-shared", "$<LINK_ONLY:origo-viewer-runtime>", False),
            ("origo-viewer-runtime", "$<LINK_ONLY:origo-viewer-shared>", True),
            ("origo-viewer-runtime", "$<LINK_ONLY:origo_profiler_panel>", False),
            ("origo-viewer-runtime", "$<LINK_ONLY:origo_capture_io>", False),
            ("origo-viewer-runtime", "$<LINK_ONLY:origo_rhi_test_support>", False),
            ("origo-hub-launch", "origo-viewer-runtime", False),
            ("origo-hub-launch", "$<LINK_ONLY:origo-viewer-runtime>", True),
            ("origo-hub-launch", "$<LINK_ONLY:origo_rhi_test_support>", False),
            ("origo-hub", "$<LINK_ONLY:origo_rhi_test_support>", False),
            ("origo_profiler_panel", "origo_graph_inspector", False),
            ("origo_profiler_panel", "$<LINK_ONLY:origo_graph_inspector>", True),
            ("origo_profiler_panel", "origo_rhi_test_support", False),
        )
        with TemporaryDirectory() as directory:
            root = Path(directory)
            (root / "CMakeLists.txt").write_text(
                "cmake_minimum_required(VERSION 3.24)\n"
                "project(CheckDependencies NONE)\n"
                "set(ORIGO_ENABLE_PROFILING ON)\n"
                "foreach(target IN ITEMS core geometry math render rendergraph rhi profiling_api profiling app_pacing "
                "platform app app_entry app_input app_imgui window_submission graph_profile measurement_report capture capture_io graph_capture profile_projection)\n"
                "    add_library(origo_${target} INTERFACE)\n"
                "    add_library(origo::${target} ALIAS origo_${target})\n"
                "endforeach()\n"
                "add_library(origo::imgui_input ALIAS origo_app_input)\n"
                "add_library(origo-foundry-simulation INTERFACE)\n"
                "add_library(origo-foundry-replay INTERFACE)\n"
                "add_library(origo-app-entry-tests INTERFACE)\n"
                "add_library(origo-render-geometry-tests INTERFACE)\n"
                "add_library(origo-viewer-shared INTERFACE)\n"
                "add_library(origo-viewer-runtime INTERFACE)\n"
                "add_library(origo-hub-launch INTERFACE)\n"
                "add_library(origo-hub INTERFACE)\n"
                "add_library(origo_profiler_panel INTERFACE)\n"
                "target_link_libraries(${OWNER} INTERFACE ${DEPENDENCY})\n"
                f'include("{(ROOT / "cmake/ModuleBoundaries.cmake").as_posix()}")\n', encoding="utf-8")
            for owner, dependency, accepted in cases:
                with self.subTest(owner=owner, dependency=dependency):
                    result = subprocess.run(
                        ["cmake", "-S", root, "-B", root / "build", f"-DOWNER={owner}",
                         f"-DDEPENDENCY={dependency}"], capture_output=True, text=True, errors="replace")
                    if accepted:
                        self.assertEqual(result.returncode, 0, result.stderr)
                    else:
                        self.assertNotEqual(result.returncode, 0)
                        self.assertIn(f"Unexpected dependency of {owner}", result.stderr)

    @unittest.skipUnless(shutil.which("cmake"), "Requires CMake")
    def test_foundry_links(self):
        host = "origo-foundry-offscreen"
        cases = [
            ("origo-foundry-replay", "origo::render_session", False),
            ("origo-foundry-replay", host, False),
            ("origo-foundry-tests", "origo-foundry-simulation", True),
            ("origo-foundry-tests", "origo::rhi", False),
            ("origo-foundry-submission-tests", "origo::render_session", True),
            ("origo-foundry-submission-tests", "origo_rhi_test_support", False),
            ("origo-foundry-window", "origo::render_session", True),
            ("origo-foundry-window", "origo_app_imgui", True),
            ("origo-foundry-window", "origo-viewer-runtime", False),
            ("origo-foundry-window", "origo_rhi_test_support", False),
            ("origo-foundry-replay", "origo-foundry-window", False),
            (host, "origo-foundry-window", False),
            (host, "origo::render_session", True),
            (host, "origo::app_entry", True),
            (host, "origo::app", False),
            (host, "origo-viewer-runtime", False),
            (host, "origo_app_imgui", False),
            (host, "origo_rhi_test_support", False),
        ]
        with TemporaryDirectory() as directory:
            root = Path(directory)
            (root / "CMakeLists.txt").write_text(
                "cmake_minimum_required(VERSION 3.24)\n"
                "project(CheckFoundry NONE)\n"
                "foreach(name IN ITEMS render_session app_entry app rhi graph_capture capture_io)\n"
                "    add_library(origo_${name} INTERFACE)\n"
                "    add_library(origo::${name} ALIAS origo_${name})\n"
                "endforeach()\n"
                "add_library(${OWNER} INTERFACE)\n"
                "set_property(TARGET ${OWNER} PROPERTY ${LINK_PROPERTY} ${DEPENDENCY})\n"
                f'include("{(ROOT / "cmake/ModuleBoundaries.cmake").as_posix()}")\n', encoding="utf-8")

            def configure(owner, dependency, valid, capture=True, io=True, bridge=True, public=False, window=False):
                prop = "INTERFACE_LINK_LIBRARIES" if public else "LINK_LIBRARIES"
                with self.subTest(owner=owner, dependency=dependency, capture=capture, io=io,
                                  bridge=bridge, prop=prop):
                    result = subprocess.run([
                        "cmake", "-S", root, "-B", root / "build", f"-DOWNER={owner}",
                        f"-DDEPENDENCY={dependency}", f"-DLINK_PROPERTY={prop}",
                        f"-DORIGO_BUILD_FOUNDRY_WINDOW={window}",
                        f"-DORIGO_BUILD_CAPTURE={capture}", f"-DORIGO_BUILD_CAPTURE_IO={io}",
                        "-DORIGO_APP_COMPONENTS=" + ("app_entry;graph_capture" if bridge else "app_entry"),
                    ], capture_output=True, text=True, errors="replace")
                    self.assertEqual(result.returncode == 0, valid, result.stderr)
                    if not valid:
                        self.assertIn(f"Unexpected dependency of {owner}", result.stderr)

            for case in cases:
                configure(*case)
            configure("origo-hub-launch", "origo-foundry-window", False)
            configure("origo-hub-launch", "origo-foundry-window", True, window=True)
            configure("origo-hub-launch", "origo-foundry-window", False, window=True, public=True)
            configure("origo-foundry-window", "origo_app_imgui", False, public=True)
            configure(host, "origo::render_session", False, public=True)
            for link in ("origo::graph_capture", "origo::capture_io"):
                configure(host, link, True)
                configure(host, link, False, capture=False)
                configure(host, link, False, io=False)
                configure(host, link, False, bridge=False)

    def test_public_dependencies(self):
        headers = {
            "profiling": ("Context", "Definition", "Session", "History"),
            "rhi": ("Device",),
            "rendergraph": ("Execution",),
            "render": ("RenderScene",),
            "devtools": ("ProfileInspection", "ProfilerPanel", "ImGuiRenderer", "ImGuiInput"),
            "app": ("Window", "ExecutionRun", "GraphCapture", "ImGuiInput"),
            "platform": ("WindowEvent",),
            "core": ("Require",),
            "geometry": ("ProceduralGeometry",),
            "math": ("Math",),
        }
        cases = (
            ("geometry/Generator.cpp", "origo/math/Math.h", None),
            ("geometry/Generator.cpp", "origo/render/RenderScene.h", "geometry -> render"),
            ("apps/geometry-foundry/Main.cpp", "origo/geometry/ProceduralGeometry.h", None),
            ("apps/geometry-foundry/Main.cpp", "origo/rhi/Device.h", "geometry-foundry -> rhi"),
            ("apps/geometry-foundry/Main.cpp", "origo/render/RenderScene.h", "geometry-foundry -> render"),
            ("apps/geometry-foundry/window/Storm.cpp", "origo/app/Window.h", None),
            ("apps/geometry-foundry/window/Storm.cpp", "imgui.h", None),
            ("apps/geometry-foundry/window/Storm.cpp", "origo/app/GraphCapture.h",
             "foundry_window -> graph_capture"),
            ("apps/geometry-foundry/Main.cpp", "origo/app/Window.h", "geometry-foundry -> app_window"),
            ("apps/geometry-foundry/Offscreen.h", "origo/app/ExecutionRun.h", None),
            ("apps/geometry-foundry/Offscreen.h", "origo/render/RenderScene.h", None),
            ("apps/geometry-foundry/Offscreen.h", "origo/rhi/Device.h", None),
            ("apps/geometry-foundry/Archive.cpp", "origo/app/GraphCapture.h", None),
            ("apps/geometry-foundry/Offscreen.h", "origo/app/Window.h", "foundry_offscreen -> app_window"),
            ("apps/viewer/shared/OrbitCamera.cpp", "imgui.h", "viewer_shared -> imgui"),
            ("apps/geometry-foundry/Output.cpp", "imgui.h", "foundry_offscreen -> imgui"),
            ("apps/geometry-foundry/World.cpp", "origo/geometry/ProceduralGeometry.h",
             "foundry_simulation -> geometry"),
            ("apps/geometry-foundry/Replay.cpp", "origo/rhi/Device.h", "foundry_simulation -> rhi"),
            ("rhi/Device.cpp", "origo/profiling/Context.h", "rhi -> profiling_api"),
            ("rhi/include/origo/rhi/Device.h", "origo/profiling/History.h", "rhi -> profiling"),
            ("rendergraph/Execution.cpp", "origo/profiling/Context.h", None),
            ("rendergraph/Execution.cpp", "Origo/Profiling/SESSION.h", "rendergraph -> profiling"),
            ("rendergraph/Execution.cpp", r"..\profiling\include\origo\profiling\History.h",
             "rendergraph -> profiling"),
            ("render/SceneGpu.cpp", "origo/profiling/Definition.h", None),
            ("render/SceneGpu.cpp", "origo/profiling/History.h", "render -> profiling"),
            ("render/include/origo/render/RenderScene.h", "origo/profiling/Context.h",
             "render -> profiling_api"),
            ("render/tests/Session.cpp", "origo/profiling/Session.h", None),
            ("profiling/include/origo/profiling/Context.h", "Session.h", "profiling_api -> profiling"),
            ("profiling/include/origo/profiling/Context.h", "origo/profiling/Definition.h", None),
            ("profiling/Recorder.cpp", "origo/core/Require.h", None),
            ("profiling/Recorder.cpp", "origo/rendergraph/Execution.h", "profiling -> rendergraph"),
            ("profiling/Recorder.cpp", "origo/rhi/Device.h", "profiling -> rhi"),
            ("profiling/Recorder.cpp", "origo/devtools/ProfilerPanel.h", "profiling -> devtools"),
            ("profiling/Recorder.cpp", "imgui.h", "profiling -> imgui"),
            ("devtools/ProfileInspection.cpp", "imgui_internal.h", "profile_inspection -> imgui"),
            ("devtools/ProfileInspection.cpp", "origo/devtools/ProfilerPanel.h",
             "profile_inspection -> devtools"),
            ("devtools/ProfilerPanel.cpp", "origo/app/Window.h", "devtools -> app_window"),
            ("devtools/ProfilerPanel.cpp", "origo/devtools/ProfileInspection.h", None),
            ("app/GraphProfile.cpp", "origo/devtools/ProfilerPanel.h", "graph_profile -> devtools"),
            ("app/ProfileProjection.cpp", "origo/rhi/Device.h", "profile_projection -> rhi"),
            ("app/GraphCapture.cpp", "origo/profiling/Session.h", "graph_capture -> profiling"),
            ("app/GraphCapture.cpp", "origo/rendergraph/Execution.h", None),
            ("app/MeasurementReport.cpp", "origo/rhi/Device.h", "measurement_report -> rhi"),
            ("app/include/origo/app/Run.h", "origo/app/Window.h", "app_entry -> app_window"),
            ("app/include/origo/app/ExecutionRun.h", "origo/core/Require.h", None),
            ("app/include/origo/app/WindowSubmission.h", "origo/devtools/ImGuiRenderer.h",
             "window_submission -> devtools"),
            ("app/WindowSubmission.cpp", "origo/app/Window.h", "window_submission -> app_window"),
            ("app/FramePacer.cpp", "origo/app/Window.h", "app_pacing -> app_window"),
            ("app/include/origo/app/FramePacer.h", "origo/profiling/History.h", "app_pacing -> profiling"),
            ("app/ImGuiSession.cpp", "origo/devtools/ProfilerPanel.h", None),
            ("app/win32/Window.cpp", "origo/devtools/ProfilerPanel.h", "app_window -> devtools"),
            ("app/include/origo/app/Window.h", "origo/rendergraph/Execution.h",
             "app_window -> rendergraph"),
            ("app/win32/Window.cpp", "imgui.h", "app_window -> imgui"),
            ("platform/win32/Win32Window.cpp", "origo/app/ImGuiInput.h", "platform -> imgui_input"),
            ("platform/win32/Win32Window.cpp", "imgui.h", "platform -> imgui"),
            ("app/win32/Window.cpp", "origo/app/ImGuiInput.h", "app_window -> imgui_input"),
            ("devtools/include/origo/devtools/ImGuiInput.h", "imgui.h", None),
            ("devtools/include/origo/devtools/ImGuiInput.h", "origo/rhi/Device.h", "imgui -> rhi"),
            ("app/ImGuiInput.cpp", "origo/platform/WindowEvent.h", None),
            ("app/ImGuiInput.cpp", "origo/devtools/ImGuiInput.h", None),
            ("app/ImGuiInput.cpp", "origo/devtools/ImGuiRenderer.h", "imgui_input -> devtools"),
            ("app/ImGuiInput.cpp", "origo/rhi/Device.h", "imgui_input -> rhi"),
            ("devtools/capture/Package.cpp", "origo/core/Require.h", None),
            ("devtools/capture/Package.cpp", "origo/rhi/Device.h", "capture -> rhi"),
            ("devtools/capture/Package.cpp", "origo/profiling/Session.h", "capture -> profiling"),
            ("devtools/capture/Package.cpp", "imgui.h", "capture -> imgui"),
        )
        with TemporaryDirectory() as directory:
            root = Path(directory)
            files = {}
            for module, names in headers.items():
                base = Path("src") / module
                for name in names:
                    path = base / "include/origo" / module / f"{name}.h"
                    (root / path).parent.mkdir(parents=True, exist_ok=True)
                    (root / path).touch()
                    files[path] = base
            (root / "src/render/CMakeLists.txt").write_text(
                "target_sources(origo_render PUBLIC FILE_SET HEADERS BASE_DIRS include "
                "FILES include/origo/render/RenderScene.h)\n", encoding="utf-8")
            for relative, include, expected in cases:
                with self.subTest(source=relative, include=include):
                    source = Path(relative) if relative.startswith("apps/") else Path("src") / relative
                    module = next(base for base in MODULES if base in source.parents)
                    (root / source).parent.mkdir(parents=True, exist_ok=True)
                    (root / source).write_text(f'#include "{include}"\n', encoding="utf-8")
                    errors = list(check_includes(root, {**files, source: module}))
                    (root / source).write_text("", encoding="utf-8")
                    if expected:
                        self.assertEqual(len(errors), 1)
                        self.assertIn(f"forbidden dependency {expected}", errors[0])
                    else:
                        self.assertEqual(errors, [])

    def test_platform_surface_headers(self):
        rhi = Path("src/rhi")
        app = Path("src/app")
        platform = rhi / "win32/include/origo/rhi/win32/Surface.h"
        common = rhi / "include/origo/rhi/Surface.h"
        window = app / "include/origo/app/Window.h"
        borrow = rhi / "win32/WindowBorrow.h"
        files = {platform: rhi, common: rhi, window: app, borrow: rhi,
                 app / "win32/Window.cpp": app, rhi / "win32/CreateSurface.cpp": rhi}
        cases = (
            (app / "win32/Window.cpp", "origo/rhi/win32/Surface.h", None),
            (rhi / "win32/CreateSurface.cpp", "WindowBorrow.h", None),
            (platform, "origo/rhi/Surface.h", None),
            (window, "origo/rhi/Surface.h", None),
            (window, "ORIGO/RHI/Win32/Surface.h", "platform-specific"),
            (common, "origo/rhi/win32/Surface.h", "platform-specific"),
            (platform, "win32/WindowBorrow.h", "private"),
            (app / "win32/Window.cpp", "win32/WindowBorrow.h", "private"),
        )
        with TemporaryDirectory() as directory:
            root = Path(directory)
            for path in files:
                (root / path).parent.mkdir(parents=True, exist_ok=True)
                (root / path).touch()
            for source, include, expected in cases:
                with self.subTest(source=source, include=include):
                    (root / source).write_text(f'#include "{include}"\n', encoding="utf-8")
                    errors = list(check_includes(root, files))
                    (root / source).write_text("", encoding="utf-8")
                    if expected:
                        self.assertEqual(len(errors), 1)
                        self.assertIn(f"reaches {expected} file", errors[0])
                    else:
                        self.assertEqual(errors, [])

    def test_render_target_direction(self):
        module = Path("src/render")
        base = module / "Base.cpp"
        public = module / "include/origo/render/Session.h"
        private = module / "SessionImpl.h"
        with TemporaryDirectory() as directory:
            root = Path(directory)
            (root / public).parent.mkdir(parents=True)
            (root / module / "CMakeLists.txt").write_text(
                "add_library(origo_render STATIC Base.cpp)\n"
                "add_library(origo_render_session STATIC SessionImpl.h)\n"
                "target_sources(origo_render_session PUBLIC FILE_SET HEADERS BASE_DIRS include\n"
                "    FILES include/origo/render/Session.h)\n", encoding="utf-8")
            (root / base).write_text('#include <origo/render/Session.h>\n#include "SessionImpl.h"\n',
                                     encoding="utf-8")
            (root / public).touch()
            (root / private).write_text('#include <origo/render/Session.h>\n', encoding="utf-8")
            errors = list(check_includes(root, dict.fromkeys((base, public, private), module)))
            self.assertEqual(len(errors), 2)
            self.assertTrue(all("reaches render-session file" in error for error in errors))

    def test_test_only_exports(self):
        foundry = Path("apps/geometry-foundry")
        graph = Path("src/rendergraph")
        render = Path("src/render")
        viewer = Path("apps/viewer")
        rhi = Path("src/rhi")
        shader = Path("src/shader")
        test_device = rhi / "tests/support/include/origo/rhi/test/TestDevice.h"
        shader_abi = rhi / "tests/bindless/shaders/BindlessProbeShared.h"
        private_test = rhi / "tests/bindless/DrawProbeSupport.h"
        public = rhi / "include/origo/rhi/Device.h"
        cases = (
            (viewer, "shared/Courtyard.cpp", "../ViewerHost.h",
             "forbidden dependency viewer_shared -> viewer"),
            (viewer, "shared/Courtyard.cpp", "origo/viewer/Run.h",
             "forbidden dependency viewer_shared -> viewer"),
            (viewer, "shared/include/origo/viewer/Camera.h", "origo/viewer/Shot.h", None),
            (viewer, "shared/include/origo/viewer/Camera.h", "origo/rhi/Device.h",
             "forbidden dependency viewer_shared -> rhi"),
            (viewer, "WindowHost.cpp", "origo/geometry-foundry/Run.h",
             "forbidden dependency viewer -> foundry_window"),
            (Path("apps/hub"), "Launch.cpp", "origo/geometry-foundry/Run.h", None),
            (Path("apps/hub"), "HubUi.cpp", "origo/geometry-foundry/Run.h",
             "forbidden dependency hub -> foundry_window"),
            (foundry, "window/Storm.cpp", "ViewerHost.h", "private"),
            (foundry, "window/Storm.cpp", "origo/rhi/test/TestDevice.h", "test-only"),
            (foundry, "Main.cpp", "window/Storm.h", "forbidden dependency geometry-foundry -> foundry_window"),
            (foundry, "Offscreen.h", "window/Storm.h", "forbidden dependency foundry_offscreen -> foundry_window"),
            (foundry, "Main.cpp", "Offscreen.h", "forbidden dependency geometry-foundry -> foundry_offscreen"),
            (foundry, "World.h", "Output.h", "forbidden dependency foundry_simulation -> foundry_offscreen"),
            (foundry, "Replay.cpp", "Submission.h", "forbidden dependency foundry_simulation -> foundry_offscreen"),
            (foundry, "SceneAdapter.cpp", "World.h", None),
            (foundry, "Offscreen.cpp", "Output.h", None),
            (foundry, "Offscreen.cpp", "ExecutionImpl.h", "private"),
            (foundry, "Offscreen.cpp", "ViewerHost.h", "private"),
            (foundry, "Offscreen.cpp", "origo/rhi/test/TestDevice.h", "test-only"),
            (viewer, "tests/CourtyardWorkTests.cpp", "origo/render/test/FixedWorkFixture.h", None),
            (viewer, "WindowHost.cpp", "origo/render/test/FixedWorkFixture.h", "test-only"),
            (viewer, "tests/CourtyardWorkTests.cpp", "SceneObservationTests.h", "private"),
            (graph, "Execution.cpp", "origo/rhi/test/TestDevice.h", "test-only"),
            (graph, "include/origo/rendergraph/Execution.h",
             "origo/rhi/test/TestDevice.h", "test-only"),
            (graph, "Execution.cpp",
             "../rhi/tests/support/include/origo/rhi/test/TestDevice.h", "test-only"),
            (rhi, "Device.cpp", "tests/support/include/origo/rhi/test/TestDevice.h", "test-only"),
            (graph, "nested/tests/Execution.cpp", "origo/rhi/test/TestDevice.h", "test-only"),
            (shader, "ShaderContainer.cpp", "BindlessProbeShared.h", "test-only"),
            (shader, "ShaderContainer.cpp", "origo/rhi/test/TestDevice.h", "test-only"),
            (shader, "tests/WriteBufferReadback.cpp", "origo/rhi/test/TestDevice.h", None),
            (graph, "tests/ExecutionTests.cpp", "origo/rhi/test/TestDevice.h", None),
            (graph, "tests/GraphPasses.cpp", "BindlessProbeShared.h", None),
            (graph, "tests/GraphPasses.cpp", "DrawProbeSupport.h", "private"),
            (graph, "Execution.cpp", "origo/rhi/Device.h", None),
            (graph, "include/origo/rendergraph/Execution.h", "ExecutionImpl.h", "private"),
            (graph, "Execution.cpp", "ExecutionImpl.h", None),
        )
        with TemporaryDirectory() as directory:
            root = Path(directory)
            targets = dict.fromkeys((test_device, shader_abi, private_test, public), rhi)
            targets[viewer / "ViewerHost.h"] = viewer
            targets[viewer / "include/origo/viewer/Run.h"] = viewer
            targets[viewer / "shared/include/origo/viewer/Shot.h"] = viewer
            for header in ("include/origo/geometry-foundry/Run.h", "window/Storm.h", "World.h", "Offscreen.h", "Output.h", "Submission.h"):
                targets[foundry / header] = foundry
            targets[graph / "ExecutionImpl.h"] = graph
            targets[render / "tests/support/include/origo/render/test/FixedWorkFixture.h"] = render
            targets[render / "tests/SceneObservationTests.h"] = render
            for target in targets:
                (root / target).parent.mkdir(parents=True, exist_ok=True)
                (root / target).touch()
            for module, relative, include, expected in cases:
                source = module / relative
                with self.subTest(source=source, include=include):
                    (root / source).parent.mkdir(parents=True, exist_ok=True)
                    header = f"<{include}>" if include.startswith("origo/") else f'"{include}"'
                    (root / source).write_text(f"#include {header}\n", encoding="utf-8")
                    violations = list(check_includes(root, {**targets, source: module}))
                    (root / source).write_text("", encoding="utf-8")
                    if expected:
                        self.assertEqual(len(violations), 1)
                        self.assertIn(f"reaches {expected} file", violations[0])
                    else:
                        self.assertEqual(violations, [])
