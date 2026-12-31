"""Exercise the actual driver imports with isolated bytecode and a clean working directory."""

import argparse
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile


def check(script, cwd, engine, missing=None):
    result = subprocess.run(
        [sys.executable, "-B", "-S", "-X", f"pycache_prefix={cwd / 'cache'}", script, "--help"],
        cwd=cwd, env=dict(os.environ, PYTHONPATH=str(engine)), capture_output=True, timeout=15)
    if missing:
        if result.returncode and b"Missing Viewer validation tool:" in result.stderr and missing in result.stderr:
            return
    elif result.returncode == 0 and b"--help" in result.stdout:
        return
    raise RuntimeError(f"{script.name} unexpected exit {result.returncode}: "
                       f"{result.stderr.decode(errors='replace')}")


def check_viewer(root, engine):
    # Move only the application. The engine tools stay in their real source tree.
    viewer = root / "external" / "project" / "viewer"
    tests = viewer / "tests"
    tests.mkdir(parents=True)
    for source in Path(__file__).resolve().parent.glob("*.py"):
        shutil.copyfile(source, tests / source.name)
    cwd = root / "empty"
    cwd.mkdir()
    scripts = ("run_offscreen_check.py", "run_courtyard_capture.py", "run_measurement.py", "run_window_check.py")
    for name in scripts:
        check(tests / name, cwd, engine)

    report = engine / "src/devtools/capture/tests/viewer-window-fifo-v3.json"
    result = subprocess.run([sys.executable, "-B", "-S", tests / "run_measurement.py", "--report", report],
                            cwd=cwd, env=dict(os.environ, PYTHONPATH=str(engine)), capture_output=True, timeout=15)
    if result.returncode or b"stop=complete, success=True" not in result.stdout:
        raise RuntimeError(f"Standalone report failed: {result.stderr.decode(errors='replace')}")

    incomplete = root / "incomplete"
    incomplete.mkdir()
    for directory in (root / "external", cwd):
        capture = directory / "tools/capture"
        capture.mkdir(parents=True)
        for name in ("work_reference.py", "measurement.py"):
            for path in (directory / name, capture / name):
                path.write_text("raise RuntimeError('wrong engine')\n", encoding="utf-8")
    (cwd / "tools/__init__.py").write_text("raise RuntimeError('wrong tools')\n", encoding="utf-8")
    for name in scripts:
        script = tests / name
        check(script, cwd, incomplete, b"measurement.py" if name == "run_measurement.py" else b"work_reference.py")
        check(script, cwd, engine)

    # Unlike script launches, module discovery also searches the working directory.
    imports = "import sys; sys.path.insert(0, sys.argv[1]); import run_offscreen_check, run_measurement"
    subprocess.run([sys.executable, "-B", "-S", "-c", imports, tests], cwd=cwd,
                   env=dict(os.environ, PYTHONPATH=str(engine)), check=True, timeout=15)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("tools", type=Path)
    parser.add_argument("--hub", type=Path)
    args = parser.parse_args()
    with tempfile.TemporaryDirectory() as temp:
        root = Path(temp)
        engine = args.tools.resolve().parent
        if args.hub:
            for name in ("run_handoff.py", "run_console.py", "run_profile_handoff.py"):
                check(args.hub.resolve() / name, root, engine)
        else:
            check_viewer(root, engine)
