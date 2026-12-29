"""Check the installed standalone clear on an unobstructed Windows desktop."""

import argparse
import json
import os
from pathlib import Path
import re
import subprocess
import sys
import time

if not __package__:
    sys.path.insert(0, str(Path(__file__).resolve().parents[4]))
from tools.d3d12_diagnostics import D3D12_DEBUG_ENV, d3d12_evidence
from tools.rhi_diagnostics import check_teardown
from tools.vulkan_layers import check_layers, layer_environment, layer_settings
from tools.win32_window import Win32Window
from tools.window_checks import check_releases, read_identity, read_log, read_releases, read_swapchains, require


FRAME = re.compile(r"^Completed generation=(?P<generation>\d+) point=(?P<point>\d+) "
                   r"color=(red|blue) present=(.+)$", re.M)
RGB = {"blue": [0, 0, 255], "red": [255, 0, 0]}
TIMEOUT = 30


def check_pixels(samples, color):
    require(samples and len(samples) == 6, "Missing or obscured desktop samples")
    for sample in samples:
        require(sample["rgb"] == RGB[color], f"Expected {color} at {sample['client']}, got {sample['rgb']}")


def drive(child, log, graph, events):
    window = Win32Window(child.pid, "OrigoExternalWindow")
    deadline = time.monotonic() + TIMEOUT

    def wait(label, predicate):
        problem = None
        while time.monotonic() < deadline:
            require(child.poll() is None, f"Exited before {label}")
            if window.find():
                require(not window.is_foreground(), "Background window took focus")
                try:
                    if predicate():
                        return
                except ValueError as error:
                    # Desktop composition can still show the previous frame.
                    problem = error
            time.sleep(0.04)
        raise TimeoutError(label) from problem

    def frame(size, color, generation):
        event = {"extent": size, "color": color, "generation": generation}
        events.append(event)

        def ready():
            if window.is_minimized() or window.client_extent() != size:
                return False
            frames = FRAME.findall(read_log(log))
            if len(frames) != len(events):
                return False
            current, point, actual, status = frames[-1]
            if int(current) != generation or actual != color or status not in ("presented", "suboptimal"):
                return False
            samples = window.desktop_pixels(((size[0] - 8, size[1] - 8),))
            event.update(point=int(point), samples=samples)
            check_pixels(samples, color)
            return True

        wait(f"{color} at {size} on generation {generation}", ready)

    wait("window", lambda: not window.is_minimized())
    window.expose_for_sampling()
    frame((640, 360), "blue", 1)
    window.enter()
    frame((640, 360), "red", 1)
    for generation, size in enumerate(((704, 400), (768, 448)), 2):
        window.resize(*size)
        frame(size, "red", generation)
    window.minimize()
    wait("pause", lambda: window.is_minimized() and "Paused\n" in read_log(log))
    require(len(FRAME.findall(read_log(log))) == len(events), "Output while minimized")
    window.restore()
    frame((768, 448), "red", 4)
    if graph:
        window.escape()
        wait("submitted image", lambda: "Awaiting close point=" in read_log(log))
    window.close()
    require(child.wait(timeout=max(0, deadline - time.monotonic())) == 0, "Window host failed")


def verify(text, backend, graph, events):
    check_teardown(text)
    config, device, retirement = read_identity(text, backend)
    generations = read_swapchains(text, "FIFO")
    require([(int(r["generation"]), int(r["width"]), int(r["height"])) for r in generations] ==
            [(1, 640, 360), (2, 704, 400), (3, 768, 448), (4, 768, 448)], "Unexpected generations")
    require(all(int(r["image_count"]) > 0 for r in generations), "Empty swapchain")
    require(len(events) == 5 and text.count("Paused\n") == 1, "Incomplete window lifecycle")
    frames = list(FRAME.finditer(text))
    require(len(frames) == len(events) + int(graph), "Missing or repeated output")
    require(frames[3].end() < text.find("Paused\n") < frames[4].start(), "Unexpected pause")
    released = read_releases(text)
    returns = re.findall(r"^External returned an acquired image at graphics point (\d+)$", text, re.M)
    require(returns == (["1"] if graph and backend == "vulkan" else []), "Wrong return points")
    require(text.count("Cancelled first acquisition") == int(graph), "Wrong cancellation count")
    for index, frame in enumerate(frames):
        generation, point, color, status = frame.groups()
        event = events[min(index, len(events) - 1)]
        number = event["generation"]
        require(number in released and generations[number - 1].start() < frame.start() < released[number].start()
                and (number == len(generations) or frame.start() < generations[number].start()),
                "Frame outside the active generation")
        require(int(generation) == event["generation"] and color == event["color"] and
                int(point) == index + len(returns) + 1 and status in ("presented", "suboptimal"),
                f"Unexpected output {frames[index]}")
    if graph:
        pending = re.search(r"^Awaiting close point=(\d+) gpuPending=[01]$", text, re.M)
        require(pending and pending[1] == frames[-1]["point"] and
                frames[-2].end() < pending.start() < text.find("Close requested before Present") < frames[-1].start(),
                "Close did not drain the submitted image")
    releases = check_releases(text, retirement, before=text.rfind("Completed generation="))
    require(text.count("Shutdown complete") == 1, "Missing clean shutdown")
    return {"config": config, "device": device, "retirement": retirement, "releases": releases,
            "pendingAtExitRequest": "gpuPending=1" in text if graph else None}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("program", type=Path)
    parser.add_argument("--path", choices=("graph", "rhi"), required=True)
    parser.add_argument("--backend", choices=("vulkan", "d3d12"), required=True)
    parser.add_argument("--adapter", required=True)
    parser.add_argument("--output", type=Path, required=True)
    args = parser.parse_args()
    graph = args.path == "graph"
    output = args.output.resolve()
    output.mkdir(parents=True)
    log = output / "window.log"
    program = args.program.resolve(strict=True)
    settings = layer_settings("sync") if args.backend == "vulkan" else {D3D12_DEBUG_ENV: "1"}
    system = Path(os.environ["SystemRoot"])
    settings.update(PATH=os.pathsep.join(map(str, (system / "System32", system))))
    command = [str(program), args.adapter]
    record = {"command": command, "settings": settings, "path": args.path, "events": []}
    try:
        with log.open("wb") as stream, subprocess.Popen(
                command, cwd=output, env=layer_environment(settings), stdout=stream,
                stderr=subprocess.STDOUT, creationflags=subprocess.CREATE_NO_WINDOW) as child:
            try:
                drive(child, log, graph, record["events"])
            finally:
                if child.poll() is None:
                    child.kill()
                    child.wait()
                record["exit"] = child.returncode
        text = read_log(log)
        record.update(verify(text, args.backend, graph, record["events"]))
        if args.adapter.startswith("luid:"):
            require(f"Device LUID: {args.adapter[5:].lower()}\n" in text, "Unexpected adapter LUID")
        else:
            require(record["device"].get("uuid") == args.adapter.lower(), "Unexpected adapter UUID")
        if args.backend == "vulkan":
            check_layers(text, "sync")
        else:
            validation = d3d12_evidence(text, allowed_warnings=())
            require(validation["status"] == "passed", str(validation))
            core = Path(record["device"]["runtime"]["corePath"])
            require(core.samefile(program.parent / "D3D12/D3D12Core.dll"), "Wrong Agility runtime")
        record["passed"] = True
        print(f"{args.backend} {args.path} passed, see {output}")
    finally:
        (output / "result.json").write_text(json.dumps(record, indent=2), encoding="utf-8")


if __name__ == "__main__":
    main()
