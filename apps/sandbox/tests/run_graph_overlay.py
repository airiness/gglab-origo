"""Verify the sandbox RenderGraph overlay offscreen or in a Win32 window."""

import argparse
import os
from pathlib import Path
import re
import subprocess
import sys
import tempfile
import time

ROOT = Path(__file__).resolve().parents[3]
if not __package__:
    sys.path.insert(0, str(ROOT))

from apps.sandbox.tests.win32_sandbox_window import SandboxWindow
from tools.d3d12_diagnostics import D3D12_DEBUG_ENV, d3d12_evidence
from tools.vulkan_layers import check_layers, layer_environment, layer_settings


PRESENTED_FRAME = re.compile(r"^Graph overlay presented V2 (\d+) after V1 (\d+) with ", re.MULTILINE)


def environment(backend, strict):
    if strict and backend == "vulkan":
        return layer_environment(layer_settings("sync"))
    env = os.environ.copy()
    if strict:
        env[D3D12_DEBUG_ENV] = "1"
    return env


def wait_for(child, condition):
    deadline = time.monotonic() + 12
    while time.monotonic() < deadline:
        if child.poll() is not None:
            raise ValueError(f"Sandbox exited early with {child.returncode}")
        if condition():
            return
        time.sleep(0.04)
    raise ValueError("Timed out waiting for the graph overlay")


def check_presented_frame(log_text, first_v1=0):
    for match in PRESENTED_FRAME.finditer(log_text):
        v2, v1 = map(int, match.groups())
        if v1 >= first_v1:
            if v2 != v1 + 1:
                raise ValueError(f"Expected consecutive submissions for one overlay frame, got V1 {v1} and V2 {v2}")
            return True
    return False


def check_window(child, log, desktop_pixels):
    window = SandboxWindow(child.pid)

    def text():
        return log.read_text(encoding="utf-8", errors="replace")

    wait_for(child, lambda: window.find() and check_presented_frame(text()))

    def check_pixels(alternate):
        samples = window.desktop_pixels(extra_points=((30, 24),))
        if not samples:
            return False
        background, title = samples[4]["rgb"], samples[-1]["rgb"]
        red, green, blue = background
        matches_background = red > blue > green if alternate else blue > green > red
        if not matches_background or title == background:
            return False
        print(f"Window background {background}, menu title band {title}")
        return True

    def inspector_visible(expected):
        # Sample the text rows below the two fixed menu controls.
        points = [(x, y) for y in range(94, 125, 4) for x in range(28, 144, 5)]
        samples = window.desktop_pixels(extra_points=points)
        if not samples:
            return False
        visible = any(min(sample["rgb"]) > 180 for sample in samples[-len(points):])
        return visible == expected

    if desktop_pixels:
        window.expose_for_sampling()
        wait_for(child, lambda: check_pixels(False) and inspector_visible(True))
        window.click(32, 72)
        wait_for(child, lambda: inspector_visible(False))
    # The menu is fixed at (16, 16) and its first control is the background checkbox.
    window.click(32, 48)
    wait_for(child, lambda: "Graph overlay background alternate at V1 " in text())
    requested = re.search(r"background change queued after V1 (\d+)", text())
    applied = re.search(r"background alternate at V1 (\d+)", text())
    if requested is None or int(applied[1]) != int(requested[1]) + 2:
        raise ValueError("The checkbox did not apply to V1 of the frame after its V2")
    wait_for(child, lambda: check_presented_frame(text(), first_v1=int(applied[1])))
    if desktop_pixels:
        wait_for(child, lambda: check_pixels(True))
        window.click(32, 72)
        wait_for(child, lambda: inspector_visible(True))
        print("Inspector text hidden during background change and visible again after reopening")
    window.close()


def run(executable, backend, windowed, desktop_pixels, strict, output):
    args = [str(executable.resolve()), "--backend", backend]
    if windowed:
        args.extend(["--graph-overlay", "--background"])
    with tempfile.TemporaryDirectory(prefix="origo-overlay-") as directory:
        log = Path(directory) / "overlay.log"
        try:
            with log.open("wb") as stream:
                with subprocess.Popen(args, cwd=directory, env=environment(backend, strict),
                                      stdout=stream, stderr=subprocess.STDOUT) as child:
                    try:
                        if windowed:
                            check_window(child, log, desktop_pixels)
                        code = child.wait(timeout=20)
                    finally:
                        if child.poll() is None:
                            child.kill()
                            child.wait()
        finally:
            data = log.read_bytes()
            text = log.read_text(encoding="utf-8", errors="replace")
            print(text, end="")
            if output is not None:
                output.write_bytes(data)
    if not windowed and code == 77:
        return 77
    if code != 0:
        raise ValueError(f"{executable.name} exited with {code}")
    if strict and backend == "vulkan":
        check_layers(text, "sync")
    if strict and backend == "d3d12":
        evidence = d3d12_evidence(text, allowed_warnings=())
        if evidence["status"] != "passed":
            raise ValueError(evidence["error"])
    return 0


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    executables = parser.add_mutually_exclusive_group(required=True)
    executables.add_argument("--sandbox", type=Path, help="sandbox executable for the window check")
    executables.add_argument("--overlay-test", type=Path, help="test executable for the offscreen check")
    parser.add_argument("--backend", required=True, choices=("vulkan", "d3d12"))
    parser.add_argument("--window", action="store_true")
    parser.add_argument("--desktop-pixels", action="store_true",
                        help="Also sample the visible window on the desktop")
    parser.add_argument("--strict-validation", action="store_true")
    parser.add_argument("--log", type=Path)
    args = parser.parse_args()
    if args.window != (args.sandbox is not None):
        parser.error("--sandbox and --window must be used together")
    if args.desktop_pixels and not args.window:
        parser.error("--desktop-pixels requires --window")
    try:
        return run(args.sandbox if args.window else args.overlay_test,
                   args.backend, args.window, args.desktop_pixels,
                   args.strict_validation, args.log)
    except (OSError, ValueError, subprocess.TimeoutExpired) as error:
        print(f"Graph overlay check failed: {error}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    sys.exit(main())
