"""Exercise the Viewer loader with copies of this build's programs. Never launch the host."""

from pathlib import Path
import shutil
import subprocess
import sys
import tempfile


def check(executable, source, directory):
    def load(mode, *errors):
        result = subprocess.run([executable, directory, mode], capture_output=True, timeout=10)
        if result.returncode != int(bool(errors)) or any(
                text.encode() not in result.stderr for text in errors):
            raise AssertionError((mode, errors, result.returncode, result.stderr))

    def copy(name):
        return Path(shutil.copy2(source / (name + ".orsc"), directory))

    for program in ("ClearSceneTable", "ScatterSceneTable", "ProbeScene",
                    "Geometry", "Composite", "ClearGeometry"):
        copy(program)
    load("direct")
    for program in ("ClearCompactWork", "AppendWork", "FinalizeWork"):
        copy(program)
    load("statistics")
    mesh = ("ClearMeshGroups", "ExpandMeshGroups", "FinalizeMeshDraw",
            "MeshVisibility", "ResolveVisibility")
    for program in mesh:
        copy(program)
    load("mesh")
    for program in mesh + ("ProbeScene", "AppendWork"):
        path = directory / (program + ".orsc")
        path.unlink()
        load("mesh", "cannot open", path.name)
        path.write_bytes(b"")
        load("mesh", "missing shader contents", path.name)
        shutil.copy2(source / "Composite.orsc", path)
        load("mesh", "checksum", path.name)
        copy(program)
        load("mesh")
    load("detailed", "cannot open", "ClearFixedWork.orsc")
    for program in ("ClearFixedWork", "BuildFixedWork", "ClearWorkChecks", "ConsumeWork"):
        copy(program)
    load("detailed")


if __name__ == "__main__":
    with tempfile.TemporaryDirectory() as root:
        check(Path(sys.argv[1]), Path(sys.argv[2]), Path(root))
