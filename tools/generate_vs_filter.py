"""Generate an application filter from a CMake-generated Visual Studio solution."""

import argparse
import json
from pathlib import Path, PureWindowsPath
import re
from tempfile import NamedTemporaryFile
import xml.etree.ElementTree as ET


VIEWER = PureWindowsPath("apps/viewer/origo-viewer.vcxproj")
FOUNDRY = PureWindowsPath("apps/geometry-foundry/origo-foundry.vcxproj")
REPLAY = FOUNDRY.with_name("origo-foundry-replay.vcxproj")
OFFSCREEN = FOUNDRY.with_name("origo-foundry-offscreen.vcxproj")
WORKSPACES = {
    "viewer": ("Viewer", (VIEWER,), PureWindowsPath("Tests/Viewer")),
    "foundry": ("Foundry", (FOUNDRY, REPLAY, OFFSCREEN), PureWindowsPath("Tests/Geometry Foundry")),
}
SOLUTION_FOLDER = "{2150e333-8fdc-42a3-9474-1a3956d46de8}"
SLN_PROJECT = re.compile(
    r'^Project\("([^"]+)"\) = "[^"]+", "([^"]+)", "([^"]+)"\n(.*?)^EndProject[ \t]*$',
    re.MULTILINE | re.DOTALL,
)
SLN_DEPENDENCIES = re.compile(
    r"^[ \t]*ProjectSection\(ProjectDependencies\) = postProject\n"
    r"(.*?)^[ \t]*EndProjectSection",
    re.MULTILINE | re.DOTALL,
)
SLN_NESTED_PROJECTS = re.compile(
    r"^[ \t]*GlobalSection\(NestedProjects\) = preSolution\n(.*?)^[ \t]*EndGlobalSection",
    re.MULTILINE | re.DOTALL,
)


def read_sln(solution):
    text = solution.read_text(encoding="utf-8-sig")
    records = SLN_PROJECT.findall(text)
    # CMake writes each Solution Folder's full path in its Project record.
    folders = {
        guid.casefold(): PureWindowsPath(path)
        for kind, path, guid, _ in records
        if kind.casefold() == SOLUTION_FOLDER
    }
    parents = {}
    nested = SLN_NESTED_PROJECTS.search(text)
    if nested:
        for line in nested[1].splitlines():
            child, _, parent = line.partition("=")
            parents[child.strip().casefold()] = parent.strip().casefold()

    entries = [
        (PureWindowsPath(path), guid.casefold(), body)
        for kind, path, guid, body in records
        if kind.casefold() != SOLUTION_FOLDER
    ]
    paths = {guid: path for path, guid, _ in entries}
    projects = {}
    project_folders = {}
    for path, project_id, body in entries:
        section = SLN_DEPENDENCIES.search(body)
        dependencies = []
        if section:
            for line in section[1].strip().splitlines():
                if not line.strip():
                    continue
                guid = line.partition("=")[0].strip().casefold()
                if guid not in paths:
                    raise ValueError(f"{path} depends on unknown project ID {guid}")
                dependencies.append(paths[guid])
        projects[path] = dependencies
        folder = folders.get(parents.get(project_id))
        if folder is not None:
            project_folders[path] = folder
    return projects, project_folders


def read_slnx(solution):
    model = ET.parse(solution)
    projects = {
        PureWindowsPath(project.attrib["Path"]): [
            PureWindowsPath(dependency.attrib["Project"])
            for dependency in project.findall("BuildDependency")
        ]
        for project in model.findall(".//Project")
    }
    project_folders = {
        PureWindowsPath(project.attrib["Path"]): PureWindowsPath(folder.attrib["Name"].strip("/"))
        for folder in model.findall(".//Folder")
        for project in folder.findall("Project")
    }
    return projects, project_folders


def select_projects(projects, project_folders, roots, test_folder=None):
    # Replay and offscreen are independently buildable, not dependencies of the window.
    pending = []
    for root in roots:
        matches = [p for p in projects if p.name.casefold() == root.name.casefold()]
        if len(matches) != 1:
            raise ValueError(f"expected one {root.name}, found {len(matches)}")
        if matches[0] != root:
            raise ValueError(f"expected {root}, got {matches[0]}")
        pending.append(root)
    if test_folder is not None:
        pending.extend(
            project for project, folder in project_folders.items()
            if folder == test_folder or test_folder in folder.parents
        )

    selected = set()
    while pending:
        project = pending.pop()
        if project in selected:
            continue
        selected.add(project)
        for dependency in projects[project]:
            if dependency not in projects:
                raise ValueError(f"{project} depends on missing project {dependency}")
            pending.append(dependency)

    # Preserve the solution's spelling when a dependency uses a different case.
    return [str(project) for project in sorted(projects) if project in selected]


def write_filter(output, content):
    try:
        if output.read_bytes() == content:
            return
    except FileNotFoundError:
        pass

    # Visual Studio or another launcher may read the filter while it is refreshed.
    temporary = None
    try:
        with NamedTemporaryFile(prefix=output.name + ".", dir=output.parent, delete=False) as file:
            temporary = Path(file.name)
            file.write(content)
        temporary.replace(output)
    finally:
        if temporary is not None:
            temporary.unlink(missing_ok=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("solution", type=Path, help="path to Origo.sln or Origo.slnx")
    parser.add_argument("workspace", choices=WORKSPACES)
    args = parser.parse_args()
    solution = args.solution
    readers = {".sln": read_sln, ".slnx": read_slnx}
    reader = readers.get(solution.suffix.lower())
    if reader is None:
        parser.error("solution must have a .sln or .slnx extension")

    try:
        projects, project_folders = reader(solution)
        name, roots, tests = WORKSPACES[args.workspace]
        selected = select_projects(projects, project_folders, roots, tests)
        output = solution.with_suffix(f".{name}.slnf")
        data = {"solution": {"path": solution.name, "projects": selected}}
        write_filter(output, (json.dumps(data, indent=2) + "\n").encode("utf-8"))
    except (OSError, ValueError, KeyError, ET.ParseError) as error:
        parser.exit(1, f"{solution}: {error}\n")
    print(f"{name} filter: {output} ({len(selected)} projects)")


if __name__ == "__main__":
    main()
