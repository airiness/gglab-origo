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
RHI = "src/rhi/origo_rhi.vcxproj"
GRAPH = "src/rendergraph/origo_rendergraph.vcxproj"
PREPARE = "build/prepare.vcxproj"
VALIDATE = "build/validate.vcxproj"
BOOTSTRAP = "build/bootstrap.vcxproj"
HEADER_CHECK = "src/profiling/origo_profiling_verify_interface_header_sets.vcxproj"
BINDLESS = "src/rhi/tests/bindless/bindless.vcxproj"
READBACK = "src/rhi/tests/origo-rhi-readback-tests.vcxproj"
CONTRACT = "src/rhi/tests/origo-rhi-contract-tests.vcxproj"
SWAPCHAIN = "src/rhi/tests/origo-rhi-swapchain-tests.vcxproj"
MANUAL = "src/rhi/tests/triangle/origo-rhi-triangle-tests.vcxproj"
RECORDED = "src/rhi/tests/triangle/origo-rendergraph-triangle-tests.vcxproj"
SUPPORT = "src/rhi/tests/triangle/origo_triangle_test_support.vcxproj"
DEPLOY = "src/rhi/tests/triangle/origo-triangle-runtime-shader.vcxproj"
SHADERS = "src/rhi/tests/triangle/shaders/origo-triangle-shaders-deploy.vcxproj"
TIMING = "src/rendergraph/origo-rendergraph-timing-tests.vcxproj"
EXECUTION = "src/rendergraph/origo-rendergraph-execution-tests.vcxproj"

# Project path -> (solution folder, *build dependencies). The startup project comes first.
VIEWER_PROJECTS = {
    VIEWER: ("Apps/Viewer", RUNTIME),
    RUNTIME: ("Apps/Viewer",),
    OUTPUT: ("Tests/Viewer",),
    HEADER_CHECK: ("Build Infrastructure/Header Verification",),
    "all_verify_interface_header_sets.vcxproj": ("Build Infrastructure/Header Verification", HEADER_CHECK),
    "tests/other/unrelated.vcxproj": ("Tests/RHIOther",),
}
ALL_PROJECTS = {
    HUB: ("Apps/Hub", VIEWER),
    **VIEWER_PROJECTS,
    RHI: ("Engine/RHI", PREPARE, VALIDATE),
    PREPARE: (None, BOOTSTRAP),
    VALIDATE: (None, BOOTSTRAP),
    BOOTSTRAP: (None,),
    GRAPH: ("Engine/RenderGraph", RHI),
    BINDLESS: ("Tests/RHI/Bindless",),
    READBACK: ("Tests/RHI",),
    CONTRACT: ("Tests/RHI",),
    SWAPCHAIN: ("Tests/RHI",),
    MANUAL: ("Tests/RHI", SUPPORT, DEPLOY),
    SUPPORT: ("Tests/RHI",),
    RECORDED: ("Tests/RenderGraph/Triangle", SUPPORT, DEPLOY),
    TIMING: ("Tests/RenderGraph",),
    EXECUTION: ("Tests/RenderGraph",),
    DEPLOY: ("Build Infrastructure/Shaders", SHADERS),
    SHADERS: ("Build Infrastructure/Shaders",),
    "src/app/tests/graphs/origo-independent-graph-tests.vcxproj": ("Tests/App", GRAPH),
}
SHARED = {RHI, PREPARE, VALIDATE, BOOTSTRAP, SUPPORT, DEPLOY, SHADERS}
EXPECTED_PROJECTS = {
    "RHI": SHARED | {READBACK, CONTRACT, SWAPCHAIN, MANUAL, BINDLESS},
    "RenderGraph": SHARED | {GRAPH, RECORDED, TIMING, EXECUTION},
    "Viewer": {VIEWER, RUNTIME, OUTPUT},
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

    def write_solution(self, suffix, projects, viewer=False):
        directory = suffix[1:] + ("-viewer" if viewer else "")
        solution = self.directory / directory / f"Origo{suffix}"
        solution.parent.mkdir(exist_ok=True)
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
        viewer = self.write_solution(suffix, VIEWER_PROJECTS, viewer=True)
        for name, projects in EXPECTED_PROJECTS.items():
            base = viewer if name == "Viewer" else solution
            result = self.run_tool(GENERATOR, base, name.lower())
            self.assertEqual(result.returncode, 0, result.stderr)
            output = base.with_suffix(f".{name}.slnf")
            data = json.loads(output.read_text(encoding="utf-8"))["solution"]
            self.assertEqual(data["path"], base.name)
            expected = sorted(PureWindowsPath(path) for path in projects)
            self.assertEqual(data["projects"], [str(path) for path in expected])
        return solution, viewer

    def test_solution_formats_select_the_same_projects(self):
        for suffix in FORMATS:
            with self.subTest(suffix=suffix):
                solution, viewer = self.generate_workspaces(suffix)
                result = self.run_tool(CHECKER, solution)
                self.assertEqual(result.returncode, 0, result.stderr)
                self.assertIn("startup origo-hub", result.stdout)
                self.assertIn("startup origo-viewer", result.stdout)
                for base in (solution, viewer):
                    self.assertFalse(base.with_suffix(".Sandbox.slnf").exists())

    def test_retired_or_omitted_workspace_never_generates_a_filter(self):
        for suffix in FORMATS:
            solution = self.write_solution(suffix, {
                **ALL_PROJECTS, "apps/sandbox/origo-sandbox.vcxproj": ("Apps/Sandbox",),
            })
            for args in (("sandbox",), ("Sandbox",), ()):
                with self.subTest(suffix=suffix, args=args):
                    result = self.run_tool(GENERATOR, solution, *args)
                    self.assertEqual(result.returncode, 2, result.stderr)
                    self.assertIn("Sandbox workspace is retired" if args else "workspace", result.stderr)
                    self.assertFalse(list(solution.parent.glob("*.slnf")))

    @unittest.skipUnless(os.name == "nt", "Windows batch launcher")
    def test_launcher_rejects_retired_workspace_before_studio_detection(self):
        for args in (["sandbox"], ["Sandbox", "--preset", "windows-x64"]):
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
                self.assertIn("Sandbox workspace is retired", result.stderr)

    def test_checker_rejects_wrong_solution_layout_and_hub_dependencies(self):
        for suffix in FORMATS:
            solution, _ = self.generate_workspaces(suffix)
            for projects, diagnostic in (
                ({VIEWER: VIEWER_PROJECTS[VIEWER], **ALL_PROJECTS}, "expected startup"),
                ({**ALL_PROJECTS, HEADER_CHECK: (None,)}, "Header Verification"),
                ({**ALL_PROJECTS, BOOTSTRAP: ("Build Infrastructure/Header Verification",)},
                 "Header Verification"),
                ({**ALL_PROJECTS, HUB: ("Apps/Hub",)}, "expected app folders"),
                ({**ALL_PROJECTS, HUB: ("Apps/Hub", VIEWER, READBACK)}, "unexpected test dependency"),
                ({**ALL_PROJECTS, "apps/sandbox/origo-sandbox.vcxproj": ("Apps/Sandbox",)},
                 "expected app folders"),
            ):
                with self.subTest(suffix=suffix, diagnostic=diagnostic):
                    self.write_solution(suffix, projects)
                    result = self.run_tool(CHECKER, solution)
                    self.assertEqual(result.returncode, 1, result.stderr)
                    self.assertIn(diagnostic, result.stderr)
            self.write_solution(suffix, ALL_PROJECTS)
            self.write_solution(suffix, {OUTPUT: VIEWER_PROJECTS[OUTPUT], **VIEWER_PROJECTS}, viewer=True)
            result = self.run_tool(CHECKER, solution)
            self.assertEqual(result.returncode, 1, result.stderr)
            self.assertIn(r"expected startup apps\viewer\origo-viewer.vcxproj", result.stderr)

    def test_checker_rejects_incomplete_or_retired_filters(self):
        for suffix in FORMATS:
            solution, _ = self.generate_workspaces(suffix)
            for name, missing in (("RHI", READBACK), ("RenderGraph", RECORDED)):
                with self.subTest(suffix=suffix, missing=missing):
                    # Regenerate from the broken solution: a simple freshness check would pass.
                    self.write_solution(suffix, {**ALL_PROJECTS, missing: ("Tests/Other",)})
                    result = self.run_tool(GENERATOR, solution, name.lower())
                    self.assertEqual(result.returncode, 0, result.stderr)
                    result = self.run_tool(CHECKER, solution)
                    self.assertEqual(result.returncode, 1, result.stderr)
                    self.assertIn("missing projects", result.stderr)
                    self.assertIn(Path(missing).stem, result.stderr)
                    self.write_solution(suffix, ALL_PROJECTS)
                    result = self.run_tool(GENERATOR, solution, name.lower())
                    self.assertEqual(result.returncode, 0, result.stderr)
            solution.with_suffix(".Sandbox.slnf").write_text("{}", encoding="utf-8")
            result = self.run_tool(CHECKER, solution)
            self.assertEqual(result.returncode, 1, result.stderr)
            self.assertIn("retired filter", result.stderr)

    def test_failures_preserve_existing_filter(self):
        missing_root = {**ALL_PROJECTS, GRAPH: ("Engine/RenderGraph",)}
        del missing_root[RHI]
        cases = (
            ("missing root", missing_root, "expected one origo_rhi.vcxproj, found 0"),
            ("duplicate root", {**ALL_PROJECTS, "other/origo_rhi.vcxproj": (None,)},
             "expected one origo_rhi.vcxproj, found 2"),
            ("missing dependency", {**ALL_PROJECTS, PREPARE: (None, "build/missing.vcxproj")},
             "depends on"),
        )
        for suffix in FORMATS:
            for name, projects, diagnostic in cases:
                with self.subTest(suffix=suffix, failure=name):
                    solution = self.write_solution(suffix, projects)
                    output = solution.with_suffix(".RHI.slnf")
                    previous_filter = json.dumps({
                        "solution": {"path": solution.name, "projects": ["previous.vcxproj"]},
                    }).encode("utf-8")
                    output.write_bytes(previous_filter)

                    result = self.run_tool(GENERATOR, solution, "rhi")

                    self.assertEqual(result.returncode, 1, result.stderr)
                    self.assertIn(diagnostic, result.stderr)
                    self.assertEqual(output.read_bytes(), previous_filter)

    def test_unchanged_filter_is_not_rewritten(self):
        for suffix in FORMATS:
            with self.subTest(suffix=suffix):
                solution = self.write_solution(suffix, ALL_PROJECTS)
                result = self.run_tool(GENERATOR, solution, "rhi")
                self.assertEqual(result.returncode, 0, result.stderr)
                output = solution.with_suffix(".RHI.slnf")
                previous_filter = output.read_bytes()
                old_time = 1_000_000_000_000_000_000
                os.utime(output, ns=(old_time, old_time))
                previous_mtime = output.stat().st_mtime_ns

                result = self.run_tool(GENERATOR, solution, "rhi")

                self.assertEqual(result.returncode, 0, result.stderr)
                self.assertEqual(output.read_bytes(), previous_filter)
                self.assertEqual(output.stat().st_mtime_ns, previous_mtime)
