"""Exercise required and optional Sandbox shaders in isolated Windows deployments."""

import argparse
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

if not __package__:
    sys.path.insert(0, str(Path(__file__).resolve().parents[3]))

from apps.sandbox.tests import run_graph_overlay as overlay


def expect_failure(executable, backend, action, expected, env, log):
    result = subprocess.run([executable, "--backend", backend, action, "--background"],
                            env=env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=15)
    log.write_bytes(result.stdout)
    text = result.stdout.decode(errors="replace")
    if result.returncode != 1 or expected not in text or "Graph overlay presented" in text:
        raise ValueError(f"{action} expected failure '{expected}', see {log}")
    print(f"{backend} {action}: {expected}")


def check(args):
    source = args.sandbox.resolve()
    backend = args.backend
    args.output.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix="origo-menu-deploy-") as temporary:
        root = Path(temporary)
        executable = root / source.name
        shutil.copy2(source, executable)
        if (source.parent / "D3D12").is_dir():
            shutil.copytree(source.parent / "D3D12", root / "D3D12")
        shutil.copytree(source.parent / "shaders", root / "shaders")
        ui = root / "shaders/DevtoolsOverlay/ImGui.orsc"
        triangle = root / "shaders/ToolchainSample/DrawTriangle.orsc"
        ui.rename(root / ui.name)
        env = overlay.environment(backend, True)
        expect_failure(executable, backend, "--graph-overlay", "load ImGui.orsc: cannot open",
                       env, args.output / "missing-overlay.log")
        (root / ui.name).rename(ui)
        triangle.unlink()
        for case in ("missing", "wrong-profile"):
            if case == "missing":
                reason = "cannot open"
            else:
                shutil.copy2(args.other_profile, triangle)
                profile = "spirv_1_6" if backend == "vulkan" else "sm_6_6"
                reason = f"{profile} vertex: requested shader entry was not found"
            menu_log = args.output / f"{case}-menu.log"
            overlay.run(executable, backend, True, args.desktop_pixels, True, menu_log, reason)
            message = next(line[len("Triangle unavailable: "):] for line in
                           menu_log.read_text(errors="replace").splitlines()
                           if line.startswith("Triangle unavailable: load DrawTriangle.orsc: "))
            expect_failure(executable, backend, "--draw-triangle", message,
                           env, args.output / f"{case}-cli.log")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--sandbox", required=True, type=Path)
    parser.add_argument("--backend", required=True, choices=("vulkan", "d3d12"))
    parser.add_argument("--other-profile", required=True, type=Path,
                        help="DrawTriangle.orsc compiled only for the other backend")
    parser.add_argument("--output", required=True, type=Path)
    parser.add_argument("--desktop-pixels", action="store_true",
                        help="opt in to putting the test window above others for desktop sampling")
    try:
        check(parser.parse_args())
    except (OSError, ValueError, subprocess.TimeoutExpired) as error:
        print(f"Menu deployment check failed: {error}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
