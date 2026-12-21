"""Exercise Inspector composition on a private Win32 desktop by default."""

import argparse
from contextlib import nullcontext
from pathlib import Path
import re
import subprocess
import sys
import tempfile
import time

if not __package__:
    sys.path.insert(0, str(Path(__file__).resolve().parents[4]))
from tools.rhi_diagnostics import check_teardown
from tools.vulkan_layers import check_diagnostics
from tools.win32_window import Win32Window, private_desktop
from tools.window_checks import read_releases


GENERATION = re.compile(r"^Composition swapchain generation (\d+)$", re.MULTILINE)
FRAME = re.compile(r"Composed (\d+)x(\d+) generation=(\d+) inspector=([01]) producer=(\d+) output=(\d+)")
QUADRANTS = ((255, 0, 0), (0, 255, 0), (0, 0, 255), (255, 255, 0))
TEXT_POINTS = [(x, y) for y in range(41, 54, 2) for x in range(40, 154, 2)]


def check_pixels(samples, inspector):
    if not samples or len(samples) != len(QUADRANTS) + len(TEXT_POINTS):
        raise ValueError("Desktop samples unavailable or obscured")
    ink = 0
    for index, sample in enumerate(samples):
        rgb = sample["rgb"]
        if index >= len(QUADRANTS) and inspector:
            ink += min(rgb) > 200
            continue
        expected = QUADRANTS[index] if index < len(QUADRANTS) else QUADRANTS[0]
        if any(abs(a - b) > 1 for a, b in zip(rgb, expected)):
            raise ValueError(f"At {sample['client']} expected {expected}, got {rgb}")
    if inspector and not 10 <= ink < len(TEXT_POINTS) // 2:
        raise ValueError(f"Missing or solid Inspector text: {ink} bright samples")


def check_shutdown(text):
    check_teardown(text)
    check_diagnostics(text)
    # A newly created generation may expire before its first successful frame.
    created = list(GENERATION.finditer(text))
    generations = [int(match[1]) for match in created]
    released = read_releases(text)
    if not generations or generations != sorted(set(generations)) or set(generations) != released.keys():
        raise ValueError("Each created generation must be released exactly once")
    frames = list(FRAME.finditer(text))
    if not frames or int(frames[-1][3]) != generations[-1]:
        raise ValueError("Missing frame on the final generation")
    current = released[generations[-1]]
    if current["reason"] != "shutdown" or current.start() < frames[-1].start():
        raise ValueError("Final generation must be released at shutdown after the last frame")
    lifetimes = {}
    for index, (generation, start) in enumerate(zip(generations, created)):
        end = released[generation].start()
        if end < start.start():
            raise ValueError("Swapchain released before creation")
        if index + 1 < len(created):
            end = min(end, created[index + 1].start())
        lifetimes[generation] = start.start(), end
    for frame in frames:
        begin, end = lifetimes.get(int(frame[3]), (0, 0))
        if not begin < frame.start() < end:
            raise ValueError("Frame on the wrong generation")


def drive(child, log, sample):
    window = Win32Window(child.pid, "OrigoRhiTestWindow")
    deadline = time.monotonic() + 40

    def wait(label, predicate):
        problem = None
        while child.poll() is None and time.monotonic() < deadline:
            if window.find() and window.is_foreground():
                raise RuntimeError("Test window took foreground focus")
            try:
                value = predicate()
                if value:
                    return value
            except ValueError as error:
                # Desktop composition may still show the previous present.
                problem = error
            time.sleep(0.04)
        if child.poll() == 77:
            raise SystemExit(77)
        raise RuntimeError(f"Missing {label}, child exit {child.poll()}") from problem

    def read():
        return log.read_text(encoding="utf-8", errors="replace")

    wait("window", lambda: window.find() and not window.is_minimized())
    if sample:
        window.expose_for_sampling()
    generation = output = 0

    def frame(size, inspector, rebuild=False):
        nonlocal generation, output

        def ready():
            text = read()
            matches = FRAME.findall(text)
            if not matches or window.client_extent() != size:
                return False
            w, h, current, shown, producer, point = map(int, matches[-1])
            if (w, h) != size or shown != inspector or producer <= output or point != producer + 1:
                return False
            expired = f"Composition expired generation {generation}\n" in text
            if not (current > generation if rebuild or expired else current == generation):
                return False
            if sample:
                corners = [(12, 12), (w - 12, 12), (12, h - 12), (w - 12, h - 12)]
                check_pixels(window.desktop_pixels(points=corners + TEXT_POINTS), inspector)
                print(f"Desktop {w}x{h} inspector={shown} producer={producer} output={point}: pixels passed")
            return current, point

        generation, output = wait(f"frame {size} inspector={inspector}", ready)

    frame((640, 360), False, True)
    window.enter()
    frame((640, 360), True)
    window.resize(768, 448)
    frame((768, 448), True, True)
    window.minimize()
    wait("pause", lambda: window.is_minimized() and "Composition paused" in read())
    if int(FRAME.findall(read())[-1][-1]) != output:
        raise RuntimeError("Unexpected output before restore")
    window.restore()
    frame((768, 448), True, True)
    window.enter()
    frame((768, 448), False)
    window.close()
    # As in window_lifecycle, shutdown shares the process deadline with the frame sequence.
    code = child.wait(timeout=max(0, deadline - time.monotonic()))
    if code == 0:
        check_shutdown(read())
    return code


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("program")
    parser.add_argument("shader")
    parser.add_argument("imgui")
    parser.add_argument("--backend", required=True, choices=["vulkan", "d3d12"])
    parser.add_argument("--adapter")
    parser.add_argument("--desktop-pixels", action="store_true",
                        help="Use the visible desktop and require unobstructed pixels")
    args = parser.parse_args()
    command = [args.program, args.shader, args.imgui, "--backend", args.backend, "--window"]
    if args.adapter:
        command.extend(["--adapter", args.adapter])
    context = nullcontext() if args.desktop_pixels else private_desktop()
    with tempfile.TemporaryDirectory() as directory, context as desktop:
        log = Path(directory) / "window.log"
        if desktop:
            command.extend(["--desktop", desktop])
        with log.open("wb") as stream, subprocess.Popen(command, stdout=stream, stderr=subprocess.STDOUT,
                                                       creationflags=subprocess.CREATE_NO_WINDOW) as child:
            try:
                return drive(child, log, args.desktop_pixels)
            finally:
                if child.poll() is None:
                    child.kill()
                    child.wait()
                print(log.read_text(encoding="utf-8", errors="replace"))


if __name__ == "__main__":
    sys.exit(main())
