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


FRAME_SUBMISSIONS = r"Graph overlay presented output submission (\d+) after scene submission (\d+) with "
PRESENTED_FRAME = re.compile("^" + FRAME_SUBMISSIONS, re.MULTILINE)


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


def check_presented_frame(log_text, first_scene_point=0):
    for match in PRESENTED_FRAME.finditer(log_text):
        output_point, scene_point = map(int, match.groups())
        if scene_point >= first_scene_point:
            if output_point != scene_point + 1:
                raise ValueError(f"Expected consecutive submissions for one overlay frame, "
                                 f"got scene submission {scene_point} and output submission {output_point}")
            return True
    return False


MENU_FRAME = re.compile(
    FRAME_SUBMISSIONS + r"(\d+) draws and (\d+) barriers; "
    r"case=(.*?) color=(\w+) extent=(\d+)x(\d+) generation=(\d+) encoding=(\w+) "
    r"inspector=(\d) timeMs=(\d+)")
QUADRANTS = [(255, 0, 0), (0, 255, 0), (0, 0, 255), (255, 255, 0)]


def check_samples(samples, colors):
    if not samples or len(samples) != len(colors):
        raise ValueError("Desktop samples unavailable")
    for sample, expected in zip(samples, colors):
        if any(abs(a - b) > 1 for a, b in zip(sample["rgb"], expected)):
            raise ValueError(f"At {sample['client']} expected {expected}, got {sample['rgb']}")


def check_window(child, log, desktop_pixels, unavailable=None):
    window = SandboxWindow(child.pid)

    def text():
        return log.read_text(encoding="utf-8", errors="replace")

    wait_for(child, lambda: window.find() and check_presented_frame(text()))
    if desktop_pixels:
        window.expose_for_sampling()
    last_output_point = 0

    def frame(case, color, *, inspector=True, min_generation=1, size=None):
        nonlocal last_output_point
        deadline = time.monotonic() + 12
        problem = f"No new presented {case}/{color} frame"
        while time.monotonic() < deadline and child.poll() is None:
            for record in MENU_FRAME.finditer(text()):
                output_point, scene_point, draws, barriers = map(int, record.groups()[:4])
                if (output_point <= last_output_point or (record[5], record[6]) != (case, color)
                        or int(record[11]) != inspector or int(record[9]) < min_generation):
                    continue
                width, height = int(record[7]), int(record[8])
                if (width, height) != window.client_extent() or (size and size != (width, height)):
                    continue
                if output_point != scene_point + 1 or draws < 2 or barriers < 1:
                    raise ValueError(f"Invalid output record: {record[0]}")
                if desktop_pixels:
                    points = [(x, y) for y in (8, height - 16)
                              for x in (width // 4, 3 * width // 4)]
                    srgb = record[10] == "sRGB"
                    palette = {"red": (255, 0, 0), "cyan": (0, 255, 255),
                               "triangle": (0, 188 if srgb else 128, 255),
                               "default": (99, 137, 165) if srgb else (32, 64, 96),
                               "alternate": (165, 99, 137) if srgb else (96, 32, 64)}
                    colors = QUADRANTS if color == "quadrants" else [palette[color]] * 4
                    samples = window.desktop_pixels(points=points)
                    try:
                        check_samples(samples, colors)
                    except ValueError as error:
                        problem = str(error)
                        continue
                    print(f"{case}/{color} scene submission {scene_point} "
                          f"output submission {output_point} {width}x{height}: "
                          + ", ".join(f"{p['client']}={p['rgb']}" for p in samples))
                last_output_point = output_point
                return record
            time.sleep(0.025)
        raise ValueError(problem)

    def clear_cycle():
        window.click(33, 48)
        red = frame("Clear", "red")
        cyan = frame("Clear", "cyan")
        elapsed = int(cyan[12]) - int(red[12])
        if elapsed < 1000:
            raise ValueError(f"Clear changed after only {elapsed} ms")
        print(f"Clear held red for {elapsed} ms")

    frame("Graph diagnostics", "default")
    window.click(122, 72)
    alternate = frame("Graph diagnostics", "alternate")
    requested = re.search(r"background change queued after scene submission (\d+)", text())
    if not requested or int(alternate[2]) != int(requested[1]) + 2:
        raise ValueError("Alternate background missed the next submitted color frame")
    if unavailable:
        if not any("Triangle unavailable:" in line and unavailable in line for line in text().splitlines()):
            raise ValueError(f"Missing triangle availability reason: {unavailable}")
        window.click(96, 48)
        window.click(33, 72)
        frame("Graph diagnostics", "alternate", inspector=False)
        window.click(33, 72)
        frame("Graph diagnostics", "alternate")
        clear_cycle()
        window.click(224, 48)
        frame("Graph diagnostics", "alternate")
        window.close()
        return
    window.click(222, 72)
    frame("Graph diagnostics", "quadrants")
    size = (544, 336)
    window.resize(*size)
    frame("Graph diagnostics", "quadrants", size=size, min_generation=2)
    clear_cycle()
    window.click(96, 48)
    frame("Triangle", "triangle")
    for visible in (False, True):
        window.click(33, 72)
        frame("Triangle", "triangle", inspector=visible)
        if desktop_pixels:
            points = [(x, y) for y in range(110, 150, 3) for x in range(28, 148, 4)]
            def panel_matches():
                samples = window.desktop_pixels(points=points)
                return samples and any(min(p["rgb"]) > 180 for p in samples) == visible
            wait_for(child, panel_matches)
    size = (624, 368)
    window.resize(*size)
    resized = frame("Triangle", "triangle", size=size)
    window.minimize()
    wait_for(child, lambda: window.is_minimized() and "Window paused: no drawable area" in text())
    time.sleep(0.2)
    window.restore()
    wait_for(child, lambda: "Window resumed" in text())
    paused = text().split("Window paused: no drawable area", 1)[1].split("Window resumed", 1)[0]
    if "Acquired window image" in paused or "Graph overlay presented" in paused:
        raise ValueError("Frame activity while minimized")
    frame("Triangle", "triangle", size=size, min_generation=int(resized[9]) + 1)
    clear_cycle()
    window.close()


def run(executable, backend, windowed, desktop_pixels, strict, output, unavailable=None):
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
                            check_window(child, log, desktop_pixels, unavailable)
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
    parser.add_argument("--triangle-unavailable", help="expected reason in an incomplete deployment")
    parser.add_argument("--log", type=Path)
    args = parser.parse_args()
    if args.window != (args.sandbox is not None):
        parser.error("--sandbox and --window must be used together")
    if args.desktop_pixels and not args.window:
        parser.error("--desktop-pixels requires --window")
    try:
        return run(args.sandbox if args.window else args.overlay_test,
                   args.backend, args.window, args.desktop_pixels,
                   args.strict_validation, args.log, args.triangle_unavailable)
    except (OSError, ValueError, subprocess.TimeoutExpired) as error:
        print(f"Graph overlay check failed: {error}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    sys.exit(main())
