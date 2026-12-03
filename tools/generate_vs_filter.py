"""Generate the Sandbox solution filter from a CMake-generated Visual Studio solution."""

import argparse
import json
from pathlib import Path, PureWindowsPath
import re
from tempfile import NamedTemporaryFile
import xml.etree.ElementTree as ET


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


def read_sln(solution):
    entries = [
        (PureWindowsPath(path), guid.casefold(), body)
        for kind, path, guid, body in SLN_PROJECT.findall(solution.read_text(encoding="utf-8-sig"))
        if kind.casefold() != SOLUTION_FOLDER
    ]
    paths = {guid: path for path, guid, _ in entries}
    projects = {}
    for path, _, body in entries:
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
    return projects


def read_slnx(solution):
    return {
        PureWindowsPath(project.attrib["Path"]): [
            PureWindowsPath(dependency.attrib["Project"])
            for dependency in project.findall("BuildDependency")
        ]
        for project in ET.parse(solution).findall(".//Project")
    }


def sandbox_projects(projects):
    roots = [project for project in projects if project.name.casefold() == "origo-sandbox.vcxproj"]
    if len(roots) != 1:
        raise ValueError(f"expected one origo-sandbox.vcxproj, found {len(roots)}")

    pending = roots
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
    args = parser.parse_args()
    solution = args.solution
    readers = {".sln": read_sln, ".slnx": read_slnx}
    reader = readers.get(solution.suffix.lower())
    if reader is None:
        parser.error("solution must have a .sln or .slnx extension")

    try:
        projects = sandbox_projects(reader(solution))
        output = solution.with_suffix(".Sandbox.slnf")
        data = {"solution": {"path": solution.name, "projects": projects}}
        write_filter(output, (json.dumps(data, indent=2) + "\n").encode("utf-8"))
    except (OSError, ValueError, KeyError, ET.ParseError) as error:
        parser.exit(1, f"{solution}: {error}\n")
    print(f"Sandbox filter: {output} ({len(projects)} projects)")


if __name__ == "__main__":
    main()
