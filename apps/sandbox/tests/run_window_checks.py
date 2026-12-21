"""Drive the sandbox's resize, minimize, restore and close sequences."""

import argparse
from functools import partial
from pathlib import Path
import sys

ROOT = Path(__file__).resolve().parents[3]
if not __package__:
    sys.path.insert(0, str(ROOT))

from tools.window_checks import run_suite
from tools.window_lifecycle import LIFECYCLE_CASES, parse_args, run_case, validation_modes

DEFAULT_SANDBOX = ROOT / "build/windows-vs2026-x64/Develop/origo-sandbox.exe"


def run_checks(args):
    adapter = ["--adapter", str(args.adapter)] if args.adapter else []
    backend = ["--backend", "d3d12"] if args.backend == "d3d12" else []
    scene = ["--draw-triangle"] if args.draw_triangle else []
    cases = {name: {"arguments": [*scene, "--background", *backend, *adapter],
                    "expectedSandboxExitCode": 0}
             for name in LIFECYCLE_CASES}
    check = partial(run_case, window_class="OrigoSandboxWindow", exit_key="sandboxExitCode")
    return run_suite(args, args.sandbox, "window-checks", cases, check, "sandboxExitCode",
                     layer_environments=validation_modes(args.backend), desktop_pixels=args.desktop_pixels)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--output", required=True, type=Path, help="new directory for logs and manifest")
    parser.add_argument("--sandbox", type=Path, default=DEFAULT_SANDBOX)
    args = parse_args(parser)
    try:
        return run_checks(args)
    except OSError as error:
        print(f"Window checks failed: {error}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    sys.exit(main())
