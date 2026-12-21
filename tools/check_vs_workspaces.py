"""Check the All and Viewer solutions and their open-vs filters for a Windows development preset."""

import argparse
import json
from pathlib import Path, PureWindowsPath
import xml.etree.ElementTree as ET

from generate_vs_filter import WORKSPACES, read_sln, read_slnx, select_projects


# A filter can match its solution even if a check was omitted or put in the wrong folder.
MODULE_CHECKS = {
    "rhi": {
        "origo-rhi-readback-tests",
        "origo-rhi-contract-tests",
        "origo-rhi-swapchain-tests",
        "origo-rhi-triangle-tests",
    },
    "rendergraph": {
        "origo-rendergraph-triangle-tests",
        "origo-rendergraph-timing-tests",
        "origo-rendergraph-execution-tests",
    },
}
TRIANGLE_DEPENDENCIES = {
    "origo_triangle_test_support", "origo-triangle-runtime-shader", "origo-triangle-shaders-deploy",
}


def require(condition, message):
    if not condition:
        raise ValueError(message)


def check_applications(source, paths, expected):
    # Include runtime libraries and tests so a filter cannot pull in part of another app.
    directories = {path.parts[1].lower() for path in paths
                   if len(path.parts) >= 3 and path.parts[0].lower() == "apps"}
    apps = directories
    require(apps == expected, f"{source}: expected app folders {sorted(expected)}, got {sorted(apps)}")
    for app in expected:
        exe = PureWindowsPath("apps", app, f"origo-{app}.vcxproj")
        require(exe in paths, f"{source}: missing {exe}")


def check_module_filter(path, selected, workspace):
    targets = {project.stem.casefold() for project in selected}
    missing = (MODULE_CHECKS[workspace] | TRIANGLE_DEPENDENCIES) - targets
    require(not missing, f"{path}: missing projects {sorted(missing)}")
    # The comparison runner uses two independently built programs.
    other = "rendergraph" if workspace == "rhi" else "rhi"
    unwanted = f"origo-{other}-triangle-tests"
    require(unwanted not in targets, f"{path}: unexpected dependency on {unwanted}")


def check_solution(solution, startup, workspaces):
    retired = solution.with_suffix(".Sandbox.slnf")
    require(not retired.exists(), f"{retired}: retired filter; use a clean build directory")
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
    header_folder = PureWindowsPath("Build Infrastructure/Header Verification")
    for project in projects:
        is_verifier = "_verify_" in project.stem and project.stem.endswith("_header_sets")
        require((folders.get(project) == header_folder) == is_verifier,
                f"{solution}: wrong Header Verification folder assignment for {project}")
    apps = {"hub", "viewer"} if startup == "hub" else {"viewer"}
    check_applications(solution, projects, apps)
    if startup == "hub":
        # Building just Hub must deploy the standalone Viewer without building tests.
        closure = select_projects(projects, folders, expected.name, None)
        dependencies = {PureWindowsPath(path) for path in closure}
        check_applications(expected, dependencies, apps)
        for project, folder in folders.items():
            if project in dependencies and folder.parts and folder.parts[0].casefold() == "tests":
                raise ValueError(f"{expected}: unexpected test dependency {project}")
    print(f"{solution}: {len(projects)} projects, startup {expected.stem}")

    for workspace in workspaces:
        name, primary, tests = WORKSPACES[workspace]
        path = solution.with_suffix(f".{name}.slnf")
        data = json.loads(path.read_text(encoding="utf-8-sig"))["solution"]
        require(data["path"] == solution.name, f"{path}: wrong base solution")
        selected = {PureWindowsPath(item) for item in data["projects"]}
        check_applications(path, selected, {workspace} if workspace in apps else set())
        if workspace in MODULE_CHECKS:
            check_module_filter(path, selected, workspace)
        closure = select_projects(projects, folders, primary, tests)
        require(selected == {PureWindowsPath(item) for item in closure},
                f"{path}: stale filter, regenerate the {name} workspace")
        print(f"  {name}: {len(selected)} projects")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("solution", type=Path, help="All workspace Origo.sln or Origo.slnx")
    args = parser.parse_args()
    solution = args.solution.resolve()
    if solution.suffix not in (".sln", ".slnx"):
        parser.error("expected a .sln or .slnx solution")
    viewer = solution.parent.with_name(solution.parent.name + "-viewer") / solution.name
    try:
        check_solution(solution, "hub", ("rhi", "rendergraph"))
        check_solution(viewer, "viewer", ("viewer",))
    except (OSError, ValueError, KeyError, ET.ParseError) as error:
        parser.exit(1, f"{error}\n")


if __name__ == "__main__":
    main()
