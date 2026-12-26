"""Exercise the deployment negatives with external runtime and shader directories."""

import hashlib
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile


HERE = Path(__file__).resolve().parent
PYTHON = [sys.executable, "-B", "-I", "-S"]


def identity(path):
    digest = hashlib.sha256(path.read_bytes()).digest() if path.is_file() else None
    return path.stat().st_mode, digest


def snapshot(root, output):
    return {p: identity(p) for p in root.rglob("*") if p != output and output not in p.parents}


def check(root, checker, config):
    # A local reader, a sibling shader and a runtime two levels above the bundle.
    build = root / "source" / "build" / "tools"
    runtime = root / "source" / "bin"
    build.mkdir(parents=True)
    runtime.mkdir()
    tool = Path(shutil.copy(checker, runtime))
    reader = build / "reader.pyz"
    shader = build.parent / "Composite.orsc"
    clear = runtime / "clear"
    graph = runtime / "graph"
    # Only the CPU checker may run. Missing or changed files must fail before host launch.
    for path in (reader, shader, clear, graph):
        path.write_bytes(path.name.encode())
    bundle = build / "replay.pyz"
    package = PYTHON + [HERE.parent / "build_replay.py", "--config", config, "--vulkan",
                        "--reader", reader, "--clear", clear, "--graph", graph,
                        "--shader", shader, "--graph-backends", "vulkan"]
    subprocess.run(package + ["--output", bundle, "--tool", tool], check=True)

    # A naive copy to output/relocated/../../bin would overwrite this file.
    trial = root / "trial"
    sentinel = trial / "bin" / tool.name
    sentinel.parent.mkdir(parents=True)
    sentinel.write_bytes(b"outside the test output")
    output = trial / "output"
    before = snapshot(root, output)
    subprocess.run(PYTHON + [HERE / "check_replay_run.py", bundle, "--contracts",
                              "--output", output], check=True)
    if before != snapshot(root, output):
        raise AssertionError("Relocation changed files outside the test output")
    relocated = output / "relocated"
    moved, = relocated.rglob(bundle.name)
    if moved.read_bytes() != bundle.read_bytes():
        raise AssertionError("Relocation must preserve the bundle and its inventory")
    for path in (tool, reader, shader, clear, graph):
        copy = (moved.parent / os.path.relpath(path, build)).resolve()
        if relocated not in copy.parents or identity(copy) != identity(path):
            raise AssertionError(f"Wrong relocated content or permissions for {path.name}")

    if sys.platform == "win32":
        drive = "D:" if root.drive.upper() == "C:" else "C:"
        other = Path(drive + "/") / tool.name
        refused = build / "cross-drive.pyz"
        result = subprocess.run(package + ["--output", refused, "--tool", other], capture_output=True)
        if not result.returncode or b"same drive" not in result.stderr or refused.exists():
            raise AssertionError("Cross-drive deployment must fail before writing a bundle")


if __name__ == "__main__":
    with tempfile.TemporaryDirectory() as directory:
        check(Path(directory).resolve(), Path(sys.argv[1]), sys.argv[2])
