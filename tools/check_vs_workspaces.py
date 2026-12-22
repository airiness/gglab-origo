"""Check the All and Viewer solutions and the Viewer filter for a Windows development preset."""

import argparse
import json
from pathlib import Path, PureWindowsPath
import xml.etree.ElementTree as ET

from generate_vs_filter import VIEWER_TESTS, read_sln, read_slnx, select_projects


CAPTURE = PureWindowsPath("src/devtools/capture")
CAPTURE_LIBRARY = CAPTURE / "origo_capture_io.vcxproj"
CAPTURE_TOOL = CAPTURE / "origo-capture.vcxproj"
CAPTURE_READER = CAPTURE / "origo-capture-reader.vcxproj"
CAPTURE_TESTS = CAPTURE / "origo-capture-tests.vcxproj"
CAPTURE_HEADERS = CAPTURE / "origo_capture_io_verify_interface_header_sets.vcxproj"
HEADER_FOLDER = PureWindowsPath("Build Infrastructure/Header Verification")


def require(condition, message):
    if not condition:
        raise ValueError(message)


def check_applications(source, paths, expected):
    # Include runtime libraries and tests so a filter cannot pull in part of another app.
    apps = {path.parts[1].lower() for path in paths
            if len(path.parts) >= 3 and path.parts[0].lower() == "apps"}
    require(apps == expected, f"{source}: expected app folders {sorted(expected)}, got {sorted(apps)}")
    for app in expected:
        exe = PureWindowsPath("apps", app, f"origo-{app}.vcxproj")
        require(exe in paths, f"{source}: missing {exe}")


def check_development_tools(solution, projects, folders):
    # Both Windows presets expose the tools in the unfiltered solution.
    expected = {
        PureWindowsPath("tools/shaderc/origo-shaderc.vcxproj"): "Tools",
        CAPTURE_TOOL: "Tools",
        CAPTURE_READER: "Tools",
        CAPTURE_LIBRARY: "Engine/DevTools",
        CAPTURE_TESTS: "Tests/DevTools",
        CAPTURE_HEADERS: HEADER_FOLDER,
    }
    for project, folder in expected.items():
        require(project in projects, f"{solution}: missing {project}")
        require(folders.get(project) == PureWindowsPath(folder),
                f"{solution}: expected {project} under {folder}, got {folders.get(project)}")
    for dependency in (CAPTURE_LIBRARY, CAPTURE_READER):
        require(dependency in projects[CAPTURE_TOOL],
                f"{solution}: {CAPTURE_TOOL} must build {dependency}")


def check_no_offline_tools(source, paths):
    # A regenerated filter alone cannot detect a stray build dependency.
    for project in (CAPTURE_TOOL, CAPTURE_READER, CAPTURE_TESTS, CAPTURE_HEADERS):
        require(project not in paths, f"{source}: unexpected offline capture dependency {project}")


def check_solution(solution, startup):
    for name in ("RHI", "RenderGraph"):
        retired = solution.with_suffix(f".{name}.slnf")
        require(not retired.exists(), f"{retired}: retired filter. Use a clean build directory.")
    if solution.suffix == ".slnx":
        projects, folders = read_slnx(solution)
        defaults = [PureWindowsPath(item.attrib["Path"]) for item in
                    ET.parse(solution).findall(".//Project[@DefaultStartup='true']")]
    else:
        projects, folders = read_sln(solution)
        # CMake puts the startup target first among actual projects in a legacy solution.
        defaults = list(projects)[:1]
    expected = PureWindowsPath("apps", startup, f"origo-{startup}.vcxproj")
    require(defaults == [expected], f"{solution}: expected startup {expected}, got {defaults}")
    check_development_tools(solution, projects, folders)
    for project in projects:
        is_verifier = "_verify_" in project.stem and project.stem.endswith("_header_sets")
        require((folders.get(project) == HEADER_FOLDER) == is_verifier,
                f"{solution}: wrong Header Verification folder assignment for {project}")
    apps = {"hub", "viewer"} if startup == "hub" else {"viewer"}
    check_applications(solution, projects, apps)
    if startup == "hub":
        # Building just Hub must deploy the standalone Viewer without building tests.
        closure = select_projects(projects, folders, expected.name, None)
        dependencies = {PureWindowsPath(path) for path in closure}
        check_applications(expected, dependencies, apps)
        check_no_offline_tools(expected, dependencies)
        for project, folder in folders.items():
            if project in dependencies and folder.parts and folder.parts[0].casefold() == "tests":
                raise ValueError(f"{expected}: unexpected test dependency {project}")
    else:
        path = solution.with_suffix(".Viewer.slnf")
        data = json.loads(path.read_text(encoding="utf-8-sig"))["solution"]
        require(data["path"] == solution.name, f"{path}: wrong base solution")
        selected = {PureWindowsPath(item) for item in data["projects"]}
        check_applications(path, selected, apps)
        check_no_offline_tools(path, selected)
        closure = select_projects(projects, folders, expected.name, VIEWER_TESTS)
        require(selected == {PureWindowsPath(item) for item in closure},
                f"{path}: stale filter, regenerate the Viewer workspace")
        print(f"{path}: {len(selected)} projects")
    print(f"{solution}: {len(projects)} projects, startup {expected.stem}")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("solution", type=Path, help="All workspace Origo.sln or Origo.slnx")
    args = parser.parse_args()
    solution = args.solution.resolve()
    if solution.suffix not in (".sln", ".slnx"):
        parser.error("expected a .sln or .slnx solution")
    viewer = solution.parent.with_name(solution.parent.name + "-viewer") / solution.name
    try:
        check_solution(solution, "hub")
        check_solution(viewer, "viewer")
    except (OSError, ValueError, KeyError, ET.ParseError) as error:
        parser.exit(1, f"{error}\n")


if __name__ == "__main__":
    main()
