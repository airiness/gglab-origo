"""Drive the hand-written RHI clear or DrawTriangle through both Win32 close sequences."""

import argparse
from contextlib import nullcontext
from pathlib import Path
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[3]
if not __package__:
    sys.path.insert(0, str(ROOT))

from tools.win32_window import private_desktop
from tools.window_checks import read_log, run_suite
from tools.window_lifecycle import LIFECYCLE_CASES, parse_args, run_case, validation_modes


def check(args, report, run):
    run_case(args, report, run, window_class="OrigoRhiTestWindow", exit_key="exitCode",
             escape=run["case"] == "resize-minimize-restore")


def run_checks(args, desktop):
    workload = "triangle" if args.draw_triangle else "swapchain"
    program = args.test_program or ROOT / f"build/windows-vs2026-x64/Develop/origo-rhi-{workload}-tests.exe"
    arguments = ["--window", "--backend", args.backend]
    if desktop:
        arguments.extend(("--desktop", desktop))
    if args.adapter:
        arguments.extend(("--adapter", str(args.adapter)))
    cases = {case: {"arguments": arguments, "expectedExitCode": 0,
                    "closeRequest": "WM_CLOSE" if case == "close-minimized" else "Escape"}
             for case in LIFECYCLE_CASES}
    if not args.ctest:
        return run_suite(args, program, f"rhi-{workload}-window", cases, check, "exitCode",
                         layer_environments=validation_modes(args.backend), desktop_pixels=args.desktop_pixels)

    # CTest checks host logs without requiring the Vulkan SDK or sampling visible pixels.
    modes = validation_modes(args.backend, args.backend == "vulkan" or args.no_debug_layer)
    report = {"build": {"executable": str(program.resolve())}, "layerEnvironment": modes}
    with tempfile.TemporaryDirectory() as directory:
        args.output = Path(directory)
        for name, case in cases.items():
            run = {"case": name, "log": f"{name}.log", "mode": next(iter(modes)), **case}
            try:
                check(args, report, run)
            except (OSError, ValueError, subprocess.TimeoutExpired):
                path = args.output / run["log"]
                text = read_log(path) if path.exists() else ""
                print(text, file=sys.stderr)
                if (name == LIFECYCLE_CASES[0] and run.get("exitCode") == 77 and
                        "No eligible presentation adapter." in text):
                    return 77
                print(run.get("windowPhase", name), file=sys.stderr)
                raise
    return 0


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    mode = parser.add_mutually_exclusive_group(required=True)
    mode.add_argument("--output", type=Path, help="new directory for logs and manifest")
    mode.add_argument("--ctest", action="store_true", help=argparse.SUPPRESS)
    parser.add_argument("--no-debug-layer", action="store_true", help=argparse.SUPPRESS)
    parser.add_argument("--test-program", type=Path, help="override the selected RHI test executable")
    args = parse_args(parser)
    if args.ctest and (args.api_dump or args.desktop_pixels or args.case or args.adapter):
        parser.error("use --output for acceptance options")
    if args.no_debug_layer and not (args.ctest and args.backend == "d3d12"):
        parser.error("--no-debug-layer applies only to D3D12 CTest cases")
    try:
        with nullcontext() if args.desktop_pixels else private_desktop() as desktop:
            return run_checks(args, desktop)
    except (OSError, ValueError, subprocess.TimeoutExpired) as error:
        print(f"Window checks failed: {error}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    sys.exit(main())
