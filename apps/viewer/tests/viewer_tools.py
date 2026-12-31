"""Resolve the source drivers' engine once, before importing its validation modules."""

import os
from pathlib import Path
import sys


def engine_root():
    selected = None if sys.flags.ignore_environment else os.environ.get("PYTHONPATH")
    if selected:
        if os.pathsep in selected or not Path(selected).is_absolute():
            raise ImportError("Set PYTHONPATH to one absolute Origo engine root")
        return Path(selected).resolve()

    tests = Path(__file__).resolve().parent
    if tests.parts[-3:] != ("apps", "viewer", "tests"):
        raise ImportError("Set PYTHONPATH to the Origo engine root for a separate Viewer")
    return tests.parents[2]


ENGINE = engine_root()
# Python -m and -c also search the working directory. A local tools package can
# shadow the engine's namespace package even when the engine comes first.
if Path.cwd() != Path(__file__).resolve().parent:
    sys.path[:] = [entry for entry in sys.path if entry not in ("", str(Path.cwd()))]
sys.path[:0] = [str(ENGINE / "tools/capture"), str(ENGINE)]


def require_tools(*files):
    # Do not fall through to another checkout if the selected engine is incomplete.
    tools = ENGINE / "tools"
    for name in files:
        path = tools / name
        if not path.is_file():
            raise ImportError(f"Missing Viewer validation tool: {path}")
