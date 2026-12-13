"""Check the generated All and Viewer solutions and the four open-vs filters."""

import argparse
import json
from pathlib import Path, PureWindowsPath
import xml.etree.ElementTree as ET

from generate_vs_filter import WORKSPACES, read_sln, read_slnx, select_projects


def require(condition, message):
    if not condition:
        raise ValueError(message)


def check_applications(source, paths, expected):
    # Include runtime libraries and tests so a filter cannot pull in part of another app.
    directories = {path.parts[1].lower() for path in paths
                   if len(path.parts) >= 3 and path.parts[0].lower() == "apps"}
    apps = directories & {"hub", "viewer", "sandbox"}
    require(apps == expected, f"{source}: expected app folders {sorted(expected)}, got {sorted(apps)}")
    for app in expected:
        exe = PureWindowsPath("apps", app, f"origo-{app}.vcxproj")
        require(exe in paths, f"{source}: missing {exe}")


def check_solution(solution, startup, workspaces):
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
    apps = {"hub", "viewer", "sandbox"} if startup == "hub" else {"viewer"}
    check_applications(solution, projects, apps)
    if startup == "hub":
        # Building just Hub must also deploy both standalone commands.
        closure = select_projects(projects, folders, expected.name, None)
        check_applications(expected, {PureWindowsPath(path) for path in closure}, apps)
    print(f"{solution}: {len(projects)} projects, startup {expected.stem}")

    for workspace in workspaces:
        name, primary, tests = WORKSPACES[workspace]
        path = solution.with_suffix(f".{name}.slnf")
        data = json.loads(path.read_text(encoding="utf-8-sig"))["solution"]
        require(data["path"] == solution.name, f"{path}: wrong base solution")
        selected = {PureWindowsPath(item) for item in data["projects"]}
        check_applications(path, selected, {workspace} if workspace in apps else set())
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
        check_solution(solution, "hub", ("sandbox", "rhi", "rendergraph"))
        check_solution(viewer, "viewer", ("viewer",))
    except (OSError, ValueError, KeyError, ET.ParseError) as error:
        parser.exit(1, f"{error}\n")


if __name__ == "__main__":
    main()
