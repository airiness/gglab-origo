import json
import os
from pathlib import Path, PureWindowsPath
import subprocess
import sys
from tempfile import TemporaryDirectory
import unittest
import xml.etree.ElementTree as ET


TOOLS = Path(__file__).resolve().parents[1]
GENERATOR = TOOLS / "generate_vs_filter.py"
CHECKER = TOOLS / "check_vs_workspaces.py"
CPP_PROJECT = "{8BC9CEB8-8B4A-11D0-8D11-00A0C91BC942}"
SOLUTION_FOLDER = "{2150E333-8FDC-42A3-9474-1A3956D46DE8}"
FORMATS = (".sln", ".slnx")

HUB = "apps/hub/origo-hub.vcxproj"
VIEWER = "apps/viewer/origo-viewer.vcxproj"
RUNTIME = "apps/viewer/origo-viewer-runtime.vcxproj"
OUTPUT = "apps/viewer/origo-viewer-output-tests.vcxproj"
BOOTSTRAP = "build/bootstrap.vcxproj"
HEADER_CHECK = "src/profiling/origo_profiling_verify_interface_header_sets.vcxproj"
CAPTURE = "apps/viewer/tests/origo-viewer-capture-tests.vcxproj"
SHADERC = "tools/shaderc/origo-shaderc.vcxproj"
RECORDER = "src/devtools/capture/origo_capture.vcxproj"
ARCHIVE = "src/devtools/capture/origo_capture_io.vcxproj"
PACKER = "src/devtools/capture/origo-capture.vcxproj"
READER = "src/devtools/capture/origo-capture-reader.vcxproj"
ARCHIVE_TESTS = "src/devtools/capture/origo-capture-tests.vcxproj"
ARCHIVE_HEADERS = "src/devtools/capture/origo_capture_io_verify_interface_header_sets.vcxproj"
MESH = "src/rendergraph/tests/origo-graph-mesh-tests.vcxproj"
GEOMETRY = "src/render/tests/geometry/origo-render-geometry-tests.vcxproj"
FOUNDRY = "apps/geometry-foundry/origo-foundry.vcxproj"
WINDOW = "apps/geometry-foundry/origo-foundry-window.vcxproj"
SIMULATION = "apps/geometry-foundry/origo-foundry-simulation.vcxproj"
REPLAY = "apps/geometry-foundry/origo-foundry-replay.vcxproj"
OFFSCREEN = "apps/geometry-foundry/origo-foundry-offscreen.vcxproj"
WORK = "apps/geometry-foundry/origo-foundry-offscreen-work.vcxproj"
BYTECODE = "src/render/origo_render-bytecode.vcxproj"
RENDER = "src/render/origo_render.vcxproj"
IMGUI = "src/app/origo_app_imgui.vcxproj"
SIM_TEST = "apps/geometry-foundry/origo-foundry-tests.vcxproj"
SUBMISSION = "apps/geometry-foundry/origo-foundry-submission-tests.vcxproj"
FOUNDRY_APPS = "Apps/Geometry Foundry"
FOUNDRY_TESTS = "Tests/Geometry Foundry"

# Project path -> (solution folder, *build dependencies). The startup project comes first.
SHARED_PROJECTS = {
    BOOTSTRAP: (None, SHADERC),
    SHADERC: ("Tools",),
    ARCHIVE: ("Engine/DevTools",),
    PACKER: ("Tools", ARCHIVE, READER),
    READER: ("Tools",),
    ARCHIVE_TESTS: ("Tests/DevTools", ARCHIVE, PACKER),
    ARCHIVE_HEADERS: ("Build Infrastructure/Header Verification", ARCHIVE),
    MESH: ("Tests/RenderGraph",),
    GEOMETRY: ("Tests/Render",),
}
VIEWER_PROJECTS = {
    VIEWER: ("Apps/Viewer", RUNTIME),
    RUNTIME: ("Apps/Viewer", BOOTSTRAP),
    **SHARED_PROJECTS,
    OUTPUT: ("Tests/Viewer", RUNTIME),
    CAPTURE: ("Tests/Viewer/Capture", BOOTSTRAP),
    HEADER_CHECK: ("Build Infrastructure/Header Verification",),
    "all_verify_interface_header_sets.vcxproj": ("Build Infrastructure/Header Verification", HEADER_CHECK),
    "tests/other/unrelated.vcxproj": ("Tests/ViewerOther",),
}
FOUNDRY_PROJECTS = {
    FOUNDRY: (FOUNDRY_APPS, WINDOW),
    **SHARED_PROJECTS,
    WINDOW: (FOUNDRY_APPS, SIMULATION, BOOTSTRAP, IMGUI),
    IMGUI: ("Engine/App",),
    RENDER: ("Engine/Render", BYTECODE),
    BYTECODE: ("Build Infrastructure/Shaders", SHADERC),
    SIMULATION: (FOUNDRY_APPS,),
    REPLAY: (FOUNDRY_APPS, SIMULATION),
    RECORDER: ("Engine/DevTools",),
    OFFSCREEN: (FOUNDRY_APPS, SIMULATION, RENDER, ARCHIVE, RECORDER, WORK),
    WORK: (None, BYTECODE),
    SIM_TEST: (FOUNDRY_TESTS, SIMULATION),
    SUBMISSION: (FOUNDRY_TESTS, BOOTSTRAP),
}
ALL_PROJECTS = {
    HUB: ("Apps/Hub", VIEWER, FOUNDRY),
    **VIEWER_PROJECTS,
    **{p: entry for p, entry in FOUNDRY_PROJECTS.items() if p not in (RECORDER, WORK)},
    OFFSCREEN: (FOUNDRY_APPS, SIMULATION, RENDER),
}


def slnx(projects):
    solution = ET.Element("Solution")
    folders = {None: solution}
    startup = next(iter(projects))
    for path, (folder, *dependencies) in projects.items():
        if folder not in folders:
            folders[folder] = ET.SubElement(solution, "Folder", Name=f"/{folder}/")
        project = ET.SubElement(folders[folder], "Project", Path=path)
        if path == startup:
            project.set("DefaultStartup", "true")
        for dependency in dependencies:
            ET.SubElement(project, "BuildDependency", Project=dependency)
    return ET.tostring(solution, encoding="unicode")


def sln(projects):
    # CMake writes full folder paths even for nested folders, with GUIDs for all edges.
    folders = sorted({"Tests", *(entry[0] for entry in projects.values() if entry[0])})
    ids = {path: f"{{00000000-0000-0000-0000-{i:012d}}}"
           for i, path in enumerate([*projects, *folders], 1)}
    lines = ["Microsoft Visual Studio Solution File, Format Version 12.00"]
    nested = []
    for path, (folder, *dependencies) in projects.items():
        project = PureWindowsPath(path)
        lines.append(f'Project("{CPP_PROJECT}") = "{project.stem}", "{project}", "{ids[path]}"')
        if dependencies:
            lines.append("\tProjectSection(ProjectDependencies) = postProject")
            for dependency in dependencies:
                guid = ids.get(dependency, "{FFFFFFFF-FFFF-FFFF-FFFF-FFFFFFFFFFFF}")
                lines.append(f"\t\t{guid} = {guid}")
            lines.append("\tEndProjectSection")
        lines.append("EndProject")
        if folder:
            nested.append(f"\t\t{ids[path]} = {ids[folder]}")
    for folder in folders:
        path = PureWindowsPath(folder)
        lines.append(f'Project("{SOLUTION_FOLDER}") = "{path.name}", "{path}", "{ids[folder]}"')
        lines.append("EndProject")
        parent = path.parent.as_posix()
        if parent in ids:
            nested.append(f"\t\t{ids[folder]} = {ids[parent]}")
    lines.extend(["Global", "\tGlobalSection(NestedProjects) = preSolution", *nested,
                  "\tEndGlobalSection", "EndGlobal"])
    return "\r\n".join(lines) + "\r\n"


class TestGenerateVsFilter(unittest.TestCase):
    def setUp(self):
        directory = TemporaryDirectory()
        self.addCleanup(directory.cleanup)
        self.directory = Path(directory.name)

    def write_solution(self, suffix, projects, workspace=""):
        directory = suffix[1:] + ("-" + workspace if workspace else "")
        solution = self.directory / directory / f"Origo{suffix}"
        solution.parent.mkdir(exist_ok=True)
        for path in projects:
            project = solution.parent / path
            project.parent.mkdir(exist_ok=True, parents=True)
            project.touch()
        if suffix == ".sln":
            solution.write_bytes(sln(projects).encode("utf-8-sig"))
        else:
            solution.write_text(slnx(projects), encoding="utf-8")
        return solution

    def run_tool(self, script, solution, *args):
        return subprocess.run(
            [sys.executable, "-B", str(script), str(solution), *args],
            cwd=solution.parent,
            capture_output=True,
            text=True,
            timeout=10,
        )

    def generate_workspaces(self, suffix):
        solution = self.write_solution(suffix, ALL_PROJECTS)
        viewer = self.write_solution(suffix, VIEWER_PROJECTS, "viewer")
        result = self.run_tool(GENERATOR, viewer, "viewer")
        self.assertEqual(result.returncode, 0, result.stderr)
        output = viewer.with_suffix(".Viewer.slnf")
        data = json.loads(output.read_text(encoding="utf-8"))["solution"]
        self.assertEqual(data["path"], viewer.name)
        expected = sorted(map(PureWindowsPath, (VIEWER, RUNTIME, BOOTSTRAP, SHADERC, OUTPUT, CAPTURE)))
        self.assertEqual(data["projects"], [str(path) for path in expected])
        foundry = self.write_solution(suffix, FOUNDRY_PROJECTS, "foundry")
        result = self.run_tool(GENERATOR, foundry, "foundry")
        self.assertEqual(result.returncode, 0, result.stderr)
        output = foundry.with_suffix(".Foundry.slnf")
        data = json.loads(output.read_text(encoding="utf-8"))["solution"]
        self.assertEqual(data["path"], foundry.name)
        expected = (FOUNDRY, WINDOW, SIMULATION, REPLAY, OFFSCREEN, BOOTSTRAP, SHADERC,
                    ARCHIVE, RECORDER, SIM_TEST, SUBMISSION, WORK, BYTECODE, RENDER, IMGUI)
        self.assertEqual(data["projects"], sorted(str(PureWindowsPath(p)) for p in expected))
        return solution, viewer

    def test_windows_presets_enable_foundry_and_offline_tools(self):
        # Exercise the shared setting even on CI hosts without a VS generator.
        config = json.loads((TOOLS.parent / "CMakePresets.json").read_text(encoding="utf-8"))
        presets = {item["name"]: item for item in config["configurePresets"]}
        shared = presets["windows-x64"]["cacheVariables"]
        newer = presets["windows-vs2026-x64"]
        self.assertEqual(newer["inherits"], "windows-x64")
        inherited = {**shared, **newer.get("cacheVariables", {})}
        for preset in (shared, inherited):
            for option in ("HUB", "VIEWER", "FOUNDRY", "FOUNDRY_WINDOW", "CAPTURE_IO"):
                self.assertEqual(preset["ORIGO_BUILD_" + option], "ON")
            self.assertEqual(preset["ORIGO_APP_COMPONENTS"], "app_entry")
            self.assertEqual(preset.get("ORIGO_BUILD_CAPTURE", "OFF"), "OFF")

    def test_solution_formats_select_the_same_projects(self):
        for suffix in FORMATS:
            with self.subTest(suffix=suffix):
                solution, viewer = self.generate_workspaces(suffix)
                result = self.run_tool(CHECKER, solution)
                self.assertEqual(result.returncode, 0, result.stderr)
                self.assertIn("startup origo-hub", result.stdout)
                self.assertIn("startup origo-viewer", result.stdout)
                self.assertIn("startup origo-foundry", result.stdout)
                self.assertEqual(list(solution.parent.glob("*.slnf")), [])
                self.assertEqual(list(viewer.parent.glob("*.slnf")), [viewer.with_suffix(".Viewer.slnf")])

    def test_only_standalone_workspaces_generate_filters(self):
        for suffix in FORMATS:
            solution = self.write_solution(suffix, ALL_PROJECTS)
            for args in (("all",), ("rhi",), ("rendergraph",), ("unknown",), ()):
                with self.subTest(suffix=suffix, args=args):
                    result = self.run_tool(GENERATOR, solution, *args)
                    self.assertEqual(result.returncode, 2, result.stderr)
                    self.assertIn("workspace", result.stderr)
                    self.assertFalse(list(solution.parent.glob("*.slnf")))

    @unittest.skipUnless(os.name == "nt", "Windows batch launcher")
    def test_launcher_rejects_retired_workspace_before_studio_detection(self):
        for args in (["rhi"], ["rendergraph", "--preset", "windows-vs2026-x64"],
                     ["unknown", "--preset", "windows-x64"], ["foundry", "--preset"],
                     ["foundry", "--preset", "invalid"], ["foundry", "windows-x64"],
                     ["foundry", "--preset", "windows-x64", "extra"]):
            with self.subTest(args=args):
                result = subprocess.run(
                    ["cmd.exe", "/d", "/c", "open-vs.bat", *args],
                    cwd=TOOLS.parent,
                    env={**os.environ, "PROGRAMFILES(X86)": str(self.directory)},
                    stdin=subprocess.DEVNULL,
                    capture_output=True,
                    text=True,
                    timeout=10,
                )
                self.assertEqual(result.returncode, 2, result.stderr)
                self.assertIn("Use all", result.stderr)

    @unittest.skipUnless(os.name == "nt", "Windows batch launcher")
    def test_launcher_keeps_the_existing_menu_order(self):
        # Unsupported keys followed by EOF must leave the menu without looking for VS.
        result = subprocess.run(
            ["cmd.exe", "/d", "/c", "open-vs.bat"],
            cwd=TOOLS.parent,
            env={**os.environ, "PROGRAMFILES(X86)": str(self.directory)},
            input="45", capture_output=True, text=True, timeout=10,
        )
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertIn("1. All\n2. Viewer\n3. Geometry Foundry", result.stdout)
        self.assertIn("[1-3, Enter for All]", result.stdout)

    def test_checker_rejects_wrong_solution_layout_and_hub_dependencies(self):
        for suffix in FORMATS:
            solution, _ = self.generate_workspaces(suffix)
            for projects, diagnostic in (
                ({VIEWER: VIEWER_PROJECTS[VIEWER], **ALL_PROJECTS}, "expected startup"),
                ({**ALL_PROJECTS, HEADER_CHECK: (None,)}, "Header Verification"),
                ({**ALL_PROJECTS, BOOTSTRAP: ("Build Infrastructure/Header Verification",)},
                 "Header Verification"),
                ({**ALL_PROJECTS, HUB: ("Apps/Hub",)}, "expected app folders"),
                ({**ALL_PROJECTS, HUB: ("Apps/Hub", VIEWER, FOUNDRY, OUTPUT)}, "test dependency"),
                ({**ALL_PROJECTS, HUB: ("Apps/Hub", VIEWER, FOUNDRY, REPLAY)}, "offline dependency"),
                ({**ALL_PROJECTS, HUB: ("Apps/Hub", VIEWER, FOUNDRY, OFFSCREEN)}, "offline dependency"),
                ({**ALL_PROJECTS, "apps/extra/origo-extra.vcxproj": ("Apps/Extra",)},
                 "expected app folders"),
            ):
                with self.subTest(suffix=suffix, diagnostic=diagnostic):
                    self.write_solution(suffix, projects)
                    result = self.run_tool(CHECKER, solution)
                    self.assertEqual(result.returncode, 1, result.stderr)
                    self.assertIn(diagnostic, result.stderr)
            self.write_solution(suffix, ALL_PROJECTS)
            self.write_solution(suffix, {OUTPUT: VIEWER_PROJECTS[OUTPUT], **VIEWER_PROJECTS}, "viewer")
            result = self.run_tool(CHECKER, solution)
            self.assertEqual(result.returncode, 1, result.stderr)
            self.assertIn(r"expected startup apps\viewer\origo-viewer.vcxproj", result.stderr)

    def test_checker_rejects_missing_or_misplaced_archive_projects(self):
        for suffix in FORMATS:
            solution, _ = self.generate_workspaces(suffix)
            for projects, diagnostic in (
                ({key: value for key, value in ALL_PROJECTS.items()
                  if not key.startswith("src/devtools/capture/")}, "missing"),
                ({**ALL_PROJECTS, PACKER: ("Engine/DevTools", ARCHIVE, READER)}, "origo-capture.vcxproj"),
                ({**ALL_PROJECTS, READER: ("Build Infrastructure",)}, "origo-capture-reader"),
                ({**ALL_PROJECTS, ARCHIVE: ("Tools",)}, "origo_capture_io"),
                ({**ALL_PROJECTS, ARCHIVE_TESTS: ("Tests/Viewer", ARCHIVE, PACKER)}, "origo-capture-tests"),
                ({key: value for key, value in ALL_PROJECTS.items() if key != ARCHIVE_HEADERS},
                 "verify_interface_header_sets"),
                ({**ALL_PROJECTS, PACKER: ("Tools", ARCHIVE)}, "origo-capture-reader"),
                ({**ALL_PROJECTS, PACKER: ("Tools", READER)}, "origo_capture_io"),
                ({**ALL_PROJECTS, HUB: ("Apps/Hub", VIEWER, PACKER)}, "offline capture"),
            ):
                with self.subTest(suffix=suffix, diagnostic=diagnostic):
                    self.write_solution(suffix, projects)
                    result = self.run_tool(CHECKER, solution)
                    self.assertEqual(result.returncode, 1, result.stderr)
                    self.assertIn(diagnostic, result.stderr)

    def test_viewer_filter_does_not_pull_in_offline_tools(self):
        for suffix in FORMATS:
            with self.subTest(suffix=suffix):
                solution, viewer = self.generate_workspaces(suffix)
                # A regenerated, internally consistent filter can still expose an accidental dependency.
                projects = {**VIEWER_PROJECTS, RUNTIME: ("Apps/Viewer", BOOTSTRAP, READER)}
                self.write_solution(suffix, projects, "viewer")
                generated = self.run_tool(GENERATOR, viewer, "viewer")
                self.assertEqual(generated.returncode, 0, generated.stderr)
                result = self.run_tool(CHECKER, solution)
                self.assertEqual(result.returncode, 1, result.stderr)
                self.assertIn("offline capture", result.stderr)

    def test_checker_rejects_incomplete_or_retired_filters(self):
        for suffix in FORMATS:
            solution, viewer = self.generate_workspaces(suffix)
            for name in ("RHI", "RenderGraph"):
                with self.subTest(suffix=suffix, name=name):
                    retired = solution.with_suffix(f".{name}.slnf")
                    retired.write_text("{}", encoding="utf-8")
                    result = self.run_tool(CHECKER, solution)
                    self.assertEqual(result.returncode, 1, result.stderr)
                    self.assertIn("retired filter", result.stderr)
                    retired.unlink()
            path = viewer.with_suffix(".Viewer.slnf")
            data = json.loads(path.read_text(encoding="utf-8"))
            data["solution"]["projects"].remove(str(PureWindowsPath(CAPTURE)))
            path.write_text(json.dumps(data), encoding="utf-8")
            result = self.run_tool(CHECKER, solution)
            self.assertEqual(result.returncode, 1, result.stderr)
            self.assertIn("stale filter", result.stderr)

    def test_foundry_dependencies_and_folder_membership(self):
        for suffix in FORMATS:
            solution, _ = self.generate_workspaces(suffix)
            for changes, diagnostic in (
                ({REPLAY: ("Tools", SIMULATION)}, "Apps/Geometry Foundry"),
                ({SIM_TEST: ("Tests/Viewer",)}, "Tests/Geometry Foundry"),
                ({MESH: ("Tools",)}, "Tests/RenderGraph"),
                ({GEOMETRY: ("Tests/Viewer",)}, "origo-render-geometry-tests"),
                ({WINDOW: (FOUNDRY_APPS, SIMULATION, BOOTSTRAP, OFFSCREEN)}, "offline dependency"),
                ({WINDOW: (FOUNDRY_APPS, SIMULATION, BOOTSTRAP, SUBMISSION)}, "test dependency"),
                ({OFFSCREEN: (FOUNDRY_APPS, SIMULATION, RENDER, WORK, ARCHIVE)}, "wrong Capture"),
                ({OFFSCREEN: (FOUNDRY_APPS, SIMULATION, RENDER, WORK, RECORDER)}, "wrong Capture"),
                ({WINDOW: (FOUNDRY_APPS, SIMULATION, BOOTSTRAP, REPLAY)}, "offline dependency"),
                ({WINDOW: (FOUNDRY_APPS, SIMULATION, BOOTSTRAP, PACKER)}, "offline capture"),
                ({WINDOW: (FOUNDRY_APPS, BOOTSTRAP)}, "missing dependency"),
                ({REPLAY: (FOUNDRY_APPS, WINDOW)}, "window dependency"),
                ({RUNTIME: ("Apps/Viewer",)}, "expected app folders"),
                ({HUB: ("Apps/Hub",)}, "expected app folders"),
            ):
                with self.subTest(suffix=suffix, changes=changes):
                    projects = {**FOUNDRY_PROJECTS, **changes}
                    foundry = self.write_solution(suffix, projects, "foundry")
                    self.assertEqual(self.run_tool(GENERATOR, foundry, "foundry").returncode, 0)
                    result = self.run_tool(CHECKER, solution)
                    self.assertEqual(result.returncode, 1, result.stderr)
                    self.assertIn(diagnostic, result.stderr)

    def test_foundry_tools_reject_extra_dependencies_inside_the_filter(self):
        for suffix in FORMATS:
            solution, _ = self.generate_workspaces(suffix)
            for source, extra, tool in (
                (REPLAY, SUBMISSION, REPLAY),
                (REPLAY, RENDER, REPLAY),
                (SIMULATION, SHADERC, REPLAY),
                (REPLAY, OFFSCREEN, REPLAY),
                (OFFSCREEN, IMGUI, OFFSCREEN),
                (RENDER, SIM_TEST, OFFSCREEN),
                (OFFSCREEN, REPLAY, OFFSCREEN),
            ):
                with self.subTest(suffix=suffix, source=source, extra=extra):
                    projects = FOUNDRY_PROJECTS.copy()
                    projects[source] += (extra,)
                    foundry = self.write_solution(suffix, projects, "foundry")
                    path = foundry.with_suffix(".Foundry.slnf")
                    original = path.read_bytes()
                    result = self.run_tool(GENERATOR, foundry, "foundry")
                    self.assertEqual(result.returncode, 0, result.stderr)
                    self.assertEqual(path.read_bytes(), original)
                    result = self.run_tool(CHECKER, solution)
                    self.assertEqual(result.returncode, 1, result.stderr)
                    self.assertIn(Path(tool).name, result.stderr)
            self.generate_workspaces(suffix)
            self.assertEqual(self.run_tool(CHECKER, solution).returncode, 0)

    def test_foundry_work_deployment_requires_the_capture_configuration(self):
        for suffix in FORMATS:
            solution, _ = self.generate_workspaces(suffix)
            for source, dependency in ((OFFSCREEN, WORK), (WORK, BYTECODE)):
                with self.subTest(suffix=suffix, source=source):
                    projects = FOUNDRY_PROJECTS.copy()
                    projects[source] = tuple(item for item in projects[source] if item != dependency)
                    foundry = self.write_solution(suffix, projects, "foundry")
                    result = self.run_tool(GENERATOR, foundry, "foundry")
                    self.assertEqual(result.returncode, 0, result.stderr)
                    result = self.run_tool(CHECKER, solution)
                    self.assertEqual(result.returncode, 1, result.stderr)
                    self.assertIn(Path(dependency).name, result.stderr)
            self.generate_workspaces(suffix)
            for source, extra in ((OFFSCREEN, WORK), (REPLAY, OFFSCREEN)):
                with self.subTest(suffix=suffix, extra=extra):
                    projects = ALL_PROJECTS.copy()
                    if extra == WORK:
                        projects[WORK] = FOUNDRY_PROJECTS[WORK]
                    projects[source] += (extra,)
                    self.write_solution(suffix, projects)
                    result = self.run_tool(CHECKER, solution)
                    self.assertEqual(result.returncode, 1, result.stderr)
                    self.assertIn(Path(extra).name, result.stderr)
            self.write_solution(suffix, ALL_PROJECTS)
            self.assertEqual(self.run_tool(CHECKER, solution).returncode, 0)

    def test_custom_capture_cache_reports_the_standard_scope_without_changing_it(self):
        for suffix in FORMATS:
            solution, viewer = self.generate_workspaces(suffix)
            for path, workspace in ((solution, "All"), (viewer, "Viewer")):
                with self.subTest(suffix=suffix, workspace=workspace):
                    cache = path.parent / "CMakeCache.txt"
                    custom = b"ORIGO_BUILD_CAPTURE_IO:BOOL=ON\nORIGO_BUILD_CAPTURE:BOOL=ON\n"
                    cache.write_bytes(custom)
                    result = self.run_tool(CHECKER, solution)
                    self.assertEqual(result.returncode, 1, result.stderr)
                    for text in (workspace, str(cache), "ORIGO_BUILD_CAPTURE=ON",
                                 "standard", "separate", "-DORIGO_BUILD_CAPTURE=OFF"):
                        self.assertIn(text, result.stderr)
                    self.assertEqual(cache.read_bytes(), custom)
                    cache.write_bytes(custom.replace(b"CAPTURE:BOOL=ON", b"CAPTURE:BOOL=OFF"))
                    self.assertEqual(self.run_tool(CHECKER, solution).returncode, 0)

    def test_foundry_missing_projects_and_recovery(self):
        for suffix in FORMATS:
            solution, _ = self.generate_workspaces(suffix)
            for missing in (FOUNDRY, REPLAY, OFFSCREEN):
                with self.subTest(suffix=suffix, missing=missing):
                    projects = FOUNDRY_PROJECTS.copy()
                    del projects[missing]
                    foundry = self.write_solution(suffix, projects, "foundry")
                    output = foundry.with_suffix(".Foundry.slnf")
                    previous = output.read_bytes()
                    result = self.run_tool(GENERATOR, foundry, "foundry")
                    self.assertEqual(result.returncode, 1, result.stderr)
                    self.assertIn(Path(missing).name, result.stderr)
                    self.assertEqual(output.read_bytes(), previous)
            self.write_solution(suffix, FOUNDRY_PROJECTS, "foundry")
            (foundry.parent / SUBMISSION).unlink()
            result = self.run_tool(CHECKER, solution)
            self.assertIn("missing project file", result.stderr)
            self.generate_workspaces(suffix)
            self.assertEqual(self.run_tool(CHECKER, solution).returncode, 0)

    def test_failures_preserve_existing_filter(self):
        missing_root = VIEWER_PROJECTS.copy()
        del missing_root[VIEWER]
        cases = (
            ("missing root", missing_root, "expected one origo-viewer.vcxproj, found 0"),
            ("duplicate root", {**VIEWER_PROJECTS, "other/origo-viewer.vcxproj": (None,)},
             "expected one origo-viewer.vcxproj, found 2"),
            ("missing dependency", {**VIEWER_PROJECTS, RUNTIME: (None, "build/missing.vcxproj")},
             "depends on"),
        )
        for suffix in FORMATS:
            for name, projects, diagnostic in cases:
                with self.subTest(suffix=suffix, failure=name):
                    solution = self.write_solution(suffix, projects, "viewer")
                    output = solution.with_suffix(".Viewer.slnf")
                    previous_filter = json.dumps({
                        "solution": {"path": solution.name, "projects": ["previous.vcxproj"]},
                    }).encode("utf-8")
                    output.write_bytes(previous_filter)

                    result = self.run_tool(GENERATOR, solution, "viewer")

                    self.assertEqual(result.returncode, 1, result.stderr)
                    self.assertIn(diagnostic, result.stderr)
                    self.assertEqual(output.read_bytes(), previous_filter)

    def test_unchanged_filter_is_not_rewritten(self):
        for suffix in FORMATS:
            with self.subTest(suffix=suffix):
                solution = self.write_solution(suffix, VIEWER_PROJECTS, "viewer")
                result = self.run_tool(GENERATOR, solution, "viewer")
                self.assertEqual(result.returncode, 0, result.stderr)
                output = solution.with_suffix(".Viewer.slnf")
                previous_filter = output.read_bytes()
                old_time = 1_000_000_000_000_000_000
                os.utime(output, ns=(old_time, old_time))
                previous_mtime = output.stat().st_mtime_ns

                result = self.run_tool(GENERATOR, solution, "viewer")

                self.assertEqual(result.returncode, 0, result.stderr)
                self.assertEqual(output.read_bytes(), previous_filter)
                self.assertEqual(output.stat().st_mtime_ns, previous_mtime)
