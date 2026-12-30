"""Check the solutions and application filters for a Windows development preset."""

import argparse
import json
from pathlib import Path, PureWindowsPath
import xml.etree.ElementTree as ET

from generate_vs_filter import (
    FOUNDRY, OFFSCREEN, REPLAY, VIEWER, WORKSPACES, read_sln, read_slnx, select_projects,
)


HUB = PureWindowsPath("apps/hub/origo-hub.vcxproj")
GEOMETRY_TEST = PureWindowsPath("apps/viewer/tests/geometry/origo-viewer-geometry-tests.vcxproj")
WINDOW = FOUNDRY.with_name("origo-foundry-window.vcxproj")
SIMULATION = FOUNDRY.with_name("origo-foundry-simulation.vcxproj")
OFFSCREEN_WORK = FOUNDRY.with_name("origo-foundry-offscreen-work.vcxproj")
RENDER_BYTECODE = PureWindowsPath("src/render/origo_render-bytecode.vcxproj")
REPLAY_PROJECTS = {
    REPLAY, SIMULATION, PureWindowsPath("ZERO_CHECK.vcxproj"),
    PureWindowsPath("src/core/origo_core.vcxproj"),
    PureWindowsPath("src/math/origo_math.vcxproj"),
    PureWindowsPath("src/geometry/origo_geometry.vcxproj"),
}
SHADERC = PureWindowsPath("tools/shaderc/origo-shaderc.vcxproj")
CAPTURE = PureWindowsPath("src/devtools/capture")
CAPTURE_RUNTIME = CAPTURE / "origo_capture.vcxproj"
CAPTURE_LIBRARY = CAPTURE / "origo_capture_io.vcxproj"
CAPTURE_TOOL = CAPTURE / "origo-capture.vcxproj"
CAPTURE_READER = CAPTURE / "origo-capture-reader.vcxproj"
CAPTURE_TESTS = CAPTURE / "origo-capture-tests.vcxproj"
CAPTURE_HEADERS = CAPTURE / "origo_capture_io_verify_interface_header_sets.vcxproj"
HEADER_FOLDER = PureWindowsPath("Build Infrastructure/Header Verification")


def require(condition, message):
    if not condition:
        raise ValueError(message)


def check_applications(source, paths, executables):
    expected = {exe.parts[1] for exe in executables}
    # Include runtime libraries and tests so a filter cannot pull in part of another app.
    apps = {path.parts[1].lower() for path in paths
            if len(path.parts) >= 3 and path.parts[0].lower() == "apps"}
    require(apps == expected, f"{source}: expected app folders {sorted(expected)}, got {sorted(apps)}")
    for exe in executables:
        require(exe in paths, f"{source}: missing {exe}")


def check_development_tools(solution, projects, folders):
    # Both Windows presets expose the tools in the unfiltered solution.
    expected = {
        SHADERC: "Tools",
        PureWindowsPath("src/rendergraph/tests/origo-graph-mesh-tests.vcxproj"): "Tests/RenderGraph",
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


def check_no_offline_tools(source, paths, folders):
    # A regenerated filter alone cannot detect a stray build dependency.
    for project in paths:
        require(project not in (CAPTURE_TOOL, CAPTURE_READER, CAPTURE_TESTS, CAPTURE_HEADERS),
                f"{source}: unexpected offline capture dependency {project}")
        if folders.get(project) == PureWindowsPath("Tools"):
            require(project.parent == SHADERC.parent, f"{source}: unexpected tool dependency {project}")


def check_no_tests(source, paths, folders):
    for project in paths:
        folder = folders.get(project, PureWindowsPath())
        require(not folder.parts or folder.parts[0].casefold() != "tests",
                f"{source}: unexpected test dependency {project}")


def check_window(projects, folders, window):
    dependencies = {PureWindowsPath(p) for p in select_projects(projects, folders, (window,))}
    check_no_offline_tools(window, dependencies, folders)
    # Hub deploys both standalone commands. Neither window needs the other application.
    check_applications(window, dependencies, (HUB, VIEWER, FOUNDRY) if window == HUB else (window,))
    require(SHADERC in dependencies, f"{window}: missing shader compiler")
    if window == FOUNDRY:
        for dependency in (WINDOW, SIMULATION):
            require(dependency in dependencies, f"{window}: missing dependency {dependency}")
    check_no_tests(window, dependencies, folders)
    for project in dependencies:
        require(project not in (REPLAY, CAPTURE_LIBRARY, CAPTURE_RUNTIME)
                and not project.stem.casefold().startswith(OFFSCREEN.stem),
                f"{window}: unexpected offline dependency {project}")


def check_offscreen(projects, dependencies, capture):
    # app_entry is an interface target. The host needs no App runtime or UI projects.
    helpers = {
        OFFSCREEN, SIMULATION, OFFSCREEN_WORK,
        OFFSCREEN.with_name("origo-foundry-offscreen-agility-runtime.vcxproj"),
        OFFSCREEN.with_name("origo-foundry-offscreen-scene-raster.vcxproj"),
    }
    for project in dependencies:
        if FOUNDRY.parent in project.parents:
            require(project in helpers, f"{OFFSCREEN}: unexpected app dependency {project}")
        if PureWindowsPath("src/app") in project.parents or CAPTURE.parent in project.parents:
            require(project in (CAPTURE_RUNTIME, CAPTURE_LIBRARY),
                    f"{OFFSCREEN}: unexpected UI or DevTools dependency {project}")

    # The render library can already reach bytecode without deploying Work programs.
    require((OFFSCREEN_WORK in projects) == capture,
            f"{OFFSCREEN}: wrong Capture selection for {OFFSCREEN_WORK}")
    if capture:
        require(OFFSCREEN_WORK in projects[OFFSCREEN], f"{OFFSCREEN}: must build {OFFSCREEN_WORK}")
        require(RENDER_BYTECODE in projects[OFFSCREEN_WORK],
                f"{OFFSCREEN_WORK}: must build {RENDER_BYTECODE}")


def check_foundry(solution, projects, folders, standalone):
    for project in (FOUNDRY, REPLAY, OFFSCREEN, WINDOW, SIMULATION):
        require(folders.get(project) == PureWindowsPath("Apps/Geometry Foundry"),
                f"{solution}: expected {project} under Apps/Geometry Foundry")
    for name in ("origo-foundry-tests", "origo-foundry-submission-tests"):
        project = FOUNDRY.with_name(name + ".vcxproj")
        require(folders.get(project) == PureWindowsPath("Tests/Geometry Foundry"),
                f"{solution}: expected {project} under Tests/Geometry Foundry")
    for tool in (REPLAY, OFFSCREEN):
        dependencies = {PureWindowsPath(p) for p in select_projects(projects, folders, (tool,))}
        check_applications(tool, dependencies, (tool,))
        check_no_offline_tools(tool, dependencies, folders)
        require(not dependencies.intersection((FOUNDRY, WINDOW)),
                f"{tool}: unexpected window dependency")
        check_no_tests(tool, dependencies, folders)
        require(SIMULATION in dependencies, f"{tool}: missing dependency {SIMULATION}")
        if tool == REPLAY:
            # A combined filter can hide edges to other roots, tests and the renderer.
            extra = ", ".join(str(p) for p in sorted(dependencies - REPLAY_PROJECTS))
            require(not extra, f"{tool}: unexpected CPU replay dependencies {extra}")
        else:
            check_offscreen(projects, dependencies, standalone)
        for library in (CAPTURE_LIBRARY, CAPTURE_RUNTIME):
            require((library in dependencies) == (standalone and tool == OFFSCREEN),
                    f"{tool}: wrong Capture selection for {library}")


def check_capture_cache(solution, startup):
    cache = solution.parent / "CMakeCache.txt"
    if startup == "foundry" or not cache.is_file():
        return
    for line in cache.read_text(encoding="utf-8-sig").splitlines():
        if line.startswith("ORIGO_BUILD_CAPTURE:"):
            value = line.partition("=")[2].strip()
            disabled = ("", "0", "OFF", "NO", "N", "FALSE", "IGNORE", "NOTFOUND")
            if value.upper() in disabled or value.upper().endswith("-NOTFOUND"):
                return
            workspace = "All" if startup == "hub" else "Viewer"
            raise ValueError(
                f"{cache}: custom {workspace} cache with ORIGO_BUILD_CAPTURE={value}. "
                "This check covers standard workspaces only. Keep this cache and configure "
                "a separate workspace set with -DORIGO_BUILD_CAPTURE=OFF for All and Viewer."
            )


def check_solution(solution, startup):
    for name in ("RHI", "RenderGraph"):
        retired = solution.with_suffix(f".{name}.slnf")
        require(not retired.exists(), f"{retired}: retired filter. Use a clean build directory.")
    check_capture_cache(solution, startup)
    if solution.suffix == ".slnx":
        projects, folders = read_slnx(solution)
        defaults = [PureWindowsPath(item.attrib["Path"]) for item in
                    ET.parse(solution).findall(".//Project[@DefaultStartup='true']")]
    else:
        projects, folders = read_sln(solution)
        # CMake puts the startup target first among actual projects in a legacy solution.
        defaults = list(projects)[:1]
    expected = {"hub": HUB, "viewer": VIEWER, "foundry": FOUNDRY}[startup]
    require(defaults == [expected], f"{solution}: expected startup {expected}, got {defaults}")
    check_development_tools(solution, projects, folders)
    for project in projects:
        is_verifier = "_verify_" in project.stem and project.stem.endswith("_header_sets")
        require((folders.get(project) == HEADER_FOLDER) == is_verifier,
                f"{solution}: wrong Header Verification folder assignment for {project}")
        require(solution.parent.joinpath(*project.parts).is_file(),
                f"{solution}: missing project file {project}")
    windows = (HUB, VIEWER, FOUNDRY) if startup == "hub" else (expected,)
    applications = set(projects)
    if startup == "foundry":
        # RenderScene registers this CPU integration test even with Viewer disabled.
        require(folders.get(GEOMETRY_TEST) == PureWindowsPath("Tests/Viewer"),
                f"{solution}: missing or misplaced {GEOMETRY_TEST}")
        applications.remove(GEOMETRY_TEST)
    check_applications(solution, applications, windows)
    for window in windows:
        check_window(projects, folders, window)
    if FOUNDRY in windows:
        check_foundry(solution, projects, folders, startup == "foundry")
    if startup != "hub":
        name, roots, tests = WORKSPACES[startup]
        path = solution.with_suffix(f".{name}.slnf")
        data = json.loads(path.read_text(encoding="utf-8-sig"))["solution"]
        require(data["path"] == solution.name, f"{path}: wrong base solution")
        selected = [PureWindowsPath(item) for item in data["projects"]]
        check_applications(path, selected, roots)
        check_no_offline_tools(path, selected, folders)
        closure = select_projects(projects, folders, roots, tests)
        require(selected == [PureWindowsPath(item) for item in closure],
                f"{path}: stale filter, regenerate the {name} workspace")
        print(f"{path}: {len(selected)} projects")
    print(f"{solution}: {len(projects)} projects, startup {expected.stem}")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("solution", type=Path, help="All workspace Origo.sln or Origo.slnx")
    args = parser.parse_args()
    solution = args.solution.resolve()
    if solution.suffix not in (".sln", ".slnx"):
        parser.error("expected a .sln or .slnx solution")
    try:
        check_solution(solution, "hub")
        for workspace in WORKSPACES:
            directory = solution.parent.with_name(solution.parent.name + "-" + workspace)
            check_solution(directory / solution.name, workspace)
    except (OSError, ValueError, KeyError, ET.ParseError) as error:
        parser.exit(1, f"{error}\n")


if __name__ == "__main__":
    main()
