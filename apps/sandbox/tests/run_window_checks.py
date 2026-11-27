"""Drive the sandbox's resize, minimize, restore and close sequences."""

import argparse
import math
import os
from pathlib import Path
import re
import subprocess
import sys
import time
import uuid

ROOT = Path(__file__).resolve().parents[3]
if not __package__:  # Allow direct execution as well as python -m.
    sys.path.insert(0, str(ROOT))

from apps.sandbox.tests.win32_sandbox_window import SandboxWindow
from tools.d3d12_diagnostics import D3D12_DEBUG_ENV, D3D12_VALIDATION, d3d12_evidence
from tools.rhi_diagnostics import check_teardown
from tools.vulkan_layers import check_layers, layer_environment
from tools.window_checks import (ACQUIRED, CLEANUP, OUT_OF_DATE, PRESENTED, RELEASED, SWAPCHAIN,
                                 api_calls, check_api_dump, check_releases, frame_record,
                                 lines, read_completed_frames, read_identity, read_log,
                                 record_identity, require, run_suite)


DEFAULT_SANDBOX = ROOT / "build/windows-vs2026-x64/Develop/origo-sandbox.exe"

LIFECYCLE_CASES = ("resize-minimize-restore", "close-minimized")

# Two frame slots can be in flight while one more batch is being recorded.
MAX_COMMAND_POOLS = 3

# Hold longer than the sandbox's red-to-cyan timer so inactivity is not just an idle frame loop.
MINIMIZED_HOLD_SECONDS = 1.25
POLL_SECONDS = 0.02
PAUSED = "Window paused: no drawable area"
RESUMED = "Window resumed"
CLOSE_REQUEST = "Window close requested: WM_CLOSE"
DESKTOP_RGB = {"red": [255, 0, 0], "cyan": [0, 255, 255]}

def settled_generation(text, extent, color, previous=0):
    """The latest generation presented `color` at `extent` and every older one was released."""
    generations = lines(text, SWAPCHAIN)
    if not generations:
        return None
    latest = generations[-1]
    generation = int(latest["generation"])
    if generation <= previous or (int(latest["width"]), int(latest["height"])) != extent:
        return None
    tail = text[latest.end():]
    if not any(match["batch"] == color and int(match["generation"]) == generation for match in lines(tail, PRESENTED)):
        return None
    released = {int(match["generation"]) for match in lines(text, RELEASED) if match["reason"] != "shutdown"}
    return generation if released.issuperset(range(1, generation)) else None


def check_lifecycle(text, events, close_minimized, retirement):
    expected = ["open", "resize", "minimize"]
    if not close_minimized:
        expected.extend(("restore", "resize", "resize"))
    expected.append("close")
    require([event["event"] for event in events] == expected, "Incomplete Win32 lifecycle sequence")
    pause = lines(text, PAUSED)
    resume = lines(text, RESUMED)
    close = lines(text, CLOSE_REQUEST)
    require(len(pause) == len(close) == 1 and len(resume) == int(not close_minimized),
            "Missing or duplicate window pause, resume or WM_CLOSE acknowledgement")
    require(pause[0].start() < (resume[0].start() if resume else close[0].start()) <= close[0].start(),
            "Window pause, resume and close were out of order")
    minimized = events[2]
    require(minimized.get("iconic") and minimized.get("pausedMilliseconds", 0) >= 1000 * MINIMIZED_HOLD_SECONDS,
            "Win32 did not remain minimized across the color transition deadline")
    require(events[-1].get("iconic") is close_minimized, "WM_CLOSE targeted the wrong window state")
    quiet_end = resume[0].start() if resume else len(text)
    quiet = text[pause[0].end():quiet_end]
    require(not lines(quiet, ACQUIRED) and not lines(quiet, PRESENTED) and not lines(quiet, CLEANUP) and
            not lines(quiet, OUT_OF_DATE) and not lines(quiet, SWAPCHAIN) and
            not lines(quiet, r"Acquire out of date: .+"),
            "Sandbox dispatched window work while paused")

    frames = read_completed_frames(text)
    require(frames and all(event.position < close[0].start() and event.batch != "cleanup" for event in frames),
            "Frame work continued after WM_CLOSE or did not settle before a window event")
    before_pause = [event for event in frames if event.position < pause[0].start()]
    require(before_pause and all(event.batch == "red" for event in before_pause),
            "Window was not minimized before the scheduled cyan frame")
    if resume:
        restored_frames = [event for event in frames if event.position > resume[0].start()]
        require(restored_frames and all(event.batch == "cyan" for event in restored_frames),
                "Restored window did not resume with the scheduled cyan frame")

    records = lines(text, SWAPCHAIN)
    if retirement == "DXGI queue tail":
        require(all((record["format"], record["image_count"], record["mode"]) == ("RGBA8_UNORM", "2", "FIFO")
                    for record in records),
                "DXGI did not use two RGBA8_UNORM FIFO buffers")
        require(not lines(text, OUT_OF_DATE) and not lines(text, r"Acquire out of date: .+"),
                "DXGI reported an out-of-date swapchain")
    require([int(record["generation"]) for record in records] == list(range(1, len(records) + 1)),
            "Swapchain generations did not advance consecutively")
    generations = {int(record["generation"]): (int(record["width"]), int(record["height"])) for record in records}
    red_generation = settled_generation(text[:pause[0].start()], tuple(events[1]["clientExtent"]), "red")
    require(red_generation == events[1]["generation"] and red_generation > events[0]["generation"],
            "Resized swapchain was not drawn and retired before minimize")
    if resume:
        restored = events[3]
        require(restored.get("iconic") is False and restored["clientExtent"] == events[1]["clientExtent"] and
                restored["generation"] > red_generation and
                any(int(record["generation"]) == restored["generation"] and record.start() > resume[0].start()
                    for record in records), "Restore did not replace the swapchain at its previous client extent")
    drawn_generations = {event.image.generation for event in frames}
    observed_generations = []
    for event in events:
        if "generation" in event:
            observed_generations.append(event["generation"])
            require(generations.get(event["generation"]) == tuple(event["clientExtent"]) and
                    event["generation"] in drawn_generations,
                    "An observed client extent did not get a matching swapchain and frame")
        if event["event"] == "resize":
            require(event["requestedClientExtent"] == event["clientExtent"],
                    "Win32 client extent differs from the requested resize")
    require(observed_generations == sorted(set(observed_generations)),
            "A window transition did not produce a newer generation")
    last = events[-2] if resume else events[1]
    require(settled_generation(text, tuple(last["clientExtent"]), "cyan" if resume else "red") == last["generation"],
            "An old swapchain generation remained pending at close")
    return {"frames": [frame_record(image, value, batch) for _, image, value, batch in frames],
            "swapchainGenerations": [{"generation": int(record["generation"]), "extent": [int(record["width"]), int(record["height"])]}
                                     for record in records],
            "generationReleases": check_releases(text, retirement, old_in_run=True, before=close[0].start()),
            "closeAcknowledged": True}

def check_lifecycle_api_dump(text, close_minimized):
    pause = lines(text, PAUSED)[0].start()
    end = len(text) if close_minimized else lines(text, RESUMED)[0].start()
    close = lines(text, CLOSE_REQUEST)[0].start()
    for name in ("vkAcquireNextImageKHR", "vkQueueSubmit2", "vkQueuePresentKHR", "vkCreateSwapchainKHR"):
        calls = api_calls(text, name)
        require(not any(pause < call.position < end for call in calls), f"{name} was called while minimized")
        require(not any(call.position > close for call in calls), f"{name} was called after WM_CLOSE")

    creates = api_calls(text, "vkCreateSwapchainKHR")
    destroys = api_calls(text, "vkDestroySwapchainKHR")
    records = lines(text, SWAPCHAIN)
    require(creates and len(creates) == len(destroys) == len(records),
            "Native swapchain creation or destruction count differs from the generation records")
    device, surface = creates[0].field("device"), creates[0].field("surface")
    for call, record in zip(creates, records):
        require(call.result == "VkResult VK_SUCCESS (0)" and call.field("device") == device and
                call.field("surface") == surface, "Swapchain replacements did not reuse the same device and surface")
        require((call.field("width"), call.field("height")) == (record["width"], record["height"]) and
                call.position < record.start(), "Native swapchain extent differs from the generation record")
    for previous, replacement in zip(creates, creates[1:]):
        require(replacement.field("oldSwapchain") == previous.field("pSwapchain"),
                "A replacement did not retire its predecessor")
    # A handle may be reused after its previous generation is destroyed.
    live = {}
    retirement = {}
    events = [(call.position, i, call.field("pSwapchain")) for i, call in enumerate(creates, 1)]
    events.extend((call.position, None, call.field("swapchain")) for call in destroys)
    for position, generation, handle in sorted(events):
        if generation is not None:
            require(handle not in live, "Two live swapchain generations share a native handle")
            live[handle] = generation
        else:
            require(handle in live, "Destroyed a swapchain without a matching live generation")
            retirement[live.pop(handle)] = position
    require(not live and retirement[len(creates)] > close and
            all(creates[generation].position < position < close
                for generation, position in retirement.items() if generation < len(creates)),
            "Old or current generations were destroyed at the wrong time")
    return {"acquireCallsWhileMinimized": 0, "submitCallsWhileMinimized": 0, "presentCallsWhileMinimized": 0,
            "swapchainCreates": len(creates), "swapchainDestroys": len(destroys)}

def drive_window_lifecycle(command, env, log, log_path, run, timeout, desktop_pixels=False):
    deadline = time.monotonic() + timeout
    events = run["windowEvents"] = []
    with subprocess.Popen(command, env=env, stdout=log, stderr=subprocess.STDOUT) as process:
        try:
            window = SandboxWindow(process.pid)

            def wait(label, predicate):
                run["windowPhase"] = label
                while time.monotonic() < deadline:
                    code = process.poll()
                    if code is not None:
                        run["sandboxExitCode"] = code
                        raise ValueError(f"Sandbox exited before {label} (exit {code})")
                    if window.find():
                        require(not window.is_foreground(), "Background test window took foreground focus")
                        result = predicate()
                        if result:
                            return result
                    time.sleep(POLL_SECONDS)
                raise subprocess.TimeoutExpired(command, timeout)

            def await_frame(event, extent, color, previous):
                def ready():
                    if window.is_minimized() or window.client_extent() != extent:
                        return None
                    generation = settled_generation(read_log(log_path), extent, color, previous)
                    if generation and desktop_pixels:
                        samples = window.desktop_pixels()
                        if not samples or any(sample["rgb"] != DESKTOP_RGB[color] for sample in samples):
                            return None
                        event["desktopPixels"] = {"expectedRGB": DESKTOP_RGB[color], "samples": samples}
                    return generation

                source = "desktop" if desktop_pixels else "presented"
                generation = wait(f"{event['event']} {source} {color} frame at {extent[0]}x{extent[1]}", ready)
                event.update(clientExtent=list(window.client_extent()), generation=generation, iconic=False)
                return generation

            def resize(extent, color, previous):
                event = {"event": "resize", "requestedClientExtent": list(extent)}
                events.append(event)
                window.resize(*extent)
                return await_frame(event, extent, color, previous)

            wait("sandbox window creation", lambda: not window.is_minimized())
            if desktop_pixels:
                window.expose_for_sampling()
            initial = window.client_extent()
            start = {"event": "open"}
            events.append(start)
            generation = await_frame(start, initial, "red", 0)
            width, height = initial
            resized = (width + 112, height + 88)
            generation = resize(resized, "red", generation)

            minimized = {"event": "minimize"}
            events.append(minimized)
            window.minimize()
            wait("minimize acknowledgement", lambda: window.is_minimized() and PAUSED in read_log(log_path))
            minimized["iconic"] = True
            require(not any(match["batch"] == "cyan" for match in lines(read_log(log_path), PRESENTED)),
                    "The cyan frame ran before minimize")
            pause_start = time.monotonic()

            def hold_minimized():
                require(window.is_minimized(), "Window restored before the minimized interval completed")
                return time.monotonic() - pause_start >= MINIMIZED_HOLD_SECONDS

            wait("minimized interval", hold_minimized)
            minimized["pausedMilliseconds"] = int((time.monotonic() - pause_start) * 1000)
            if run["case"] != "close-minimized":
                restored = {"event": "restore"}
                events.append(restored)
                window.restore()
                wait("restore acknowledgement", lambda: not window.is_minimized() and RESUMED in read_log(log_path))
                generation = await_frame(restored, resized, "cyan", generation)
                generation = resize((width - 96, height - 24), "cyan", generation)
                resize((width + 48, height + 56), "cyan", generation)

            run["windowPhase"] = "WM_CLOSE and sandbox exit"
            events.append({"event": "close", "iconic": window.is_minimized()})
            window.close()
            code = process.wait(timeout=max(0, deadline - time.monotonic()))
            del run["windowPhase"]
            return code
        finally:
            if process.poll() is None:
                process.kill()
                process.wait()

def run_case(args, report, run):
    env = layer_environment(report["layerEnvironment"][run["mode"]])
    log_path = args.output / run["log"]
    command = [report["build"]["executable"], *run["arguments"]]
    with log_path.open("xb") as log:
        run["sandboxExitCode"] = drive_window_lifecycle(
            command, env, log, log_path, run, args.timeout, args.desktop_pixels)
    require(run["sandboxExitCode"] == 0, f"Expected sandbox exit 0, got {run['sandboxExitCode']}")
    text = read_log(log_path)
    configuration, device, retirement = read_identity(text, args.backend)
    record_identity(args, report, run, configuration, device, retirement)
    if args.backend == "d3d12":
        run["validation"] = d3d12_evidence(text)
        require(run["validation"]["status"] == "passed", run["validation"].get("error"))
    else:
        run["observedDeviceLayers"] = check_layers(text, run["mode"])
    check_teardown(text)
    close_minimized = run["case"] == "close-minimized"
    evidence = check_lifecycle(text, run["windowEvents"], close_minimized, retirement)
    run.update(evidence)
    if run["mode"] == "api-dump":
        calls = check_api_dump(text, evidence["frames"], max_command_pools=MAX_COMMAND_POOLS)
        calls.update(check_lifecycle_api_dump(text, close_minimized))
        run["realVulkanCalls"] = calls


def run_checks(args):
    adapter = ["--adapter", str(args.adapter)] if args.adapter else []
    backend = ["--backend", "d3d12"] if args.backend == "d3d12" else []
    layer_environments = {D3D12_VALIDATION: {D3D12_DEBUG_ENV: "1"}} if backend else None
    cases = {name: {"arguments": ["--window", "--background", *backend, *adapter],
                    "expectedSandboxExitCode": 0}
             for name in LIFECYCLE_CASES}
    return run_suite(args, args.sandbox, "window-checks", cases, run_case, "sandboxExitCode",
                     layer_environments=layer_environments, desktop_pixels=args.desktop_pixels)

def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--output", required=True, type=Path, help="new directory for logs and manifest")
    parser.add_argument("--sandbox", type=Path, default=DEFAULT_SANDBOX)
    parser.add_argument("--backend", choices=("vulkan", "d3d12"), default="vulkan")
    parser.add_argument("--adapter", help="Vulkan UUID or a D3D12 luid:<16 hex digits>")
    parser.add_argument("--timeout", type=float, default=30, help="per-process deadline in seconds (default: 30)")
    parser.add_argument("--case", action="append", choices=LIFECYCLE_CASES, help="run only this case; may be repeated")
    parser.add_argument("--api-dump", action="store_true", help="repeat the selected cases with the API dump layer")
    parser.add_argument("--desktop-pixels", action="store_true",
                        help="check the visible red and cyan pixels on the composed desktop")
    args = parser.parse_args()
    if not math.isfinite(args.timeout) or args.timeout <= 0:
        parser.error("--timeout must be finite and positive")
    if os.name != "nt":
        parser.error("window checks require a Windows desktop session")
    if args.backend == "d3d12":
        if args.api_dump:
            parser.error("--api-dump requires the Vulkan backend")
        if args.adapter and not re.fullmatch(r"luid:[0-9a-fA-F]{16}", args.adapter):
            parser.error("expected a D3D12 adapter as luid:<16 hex digits>")
        if args.adapter:
            args.adapter = args.adapter.lower()
    elif args.adapter:
        try:
            args.adapter = uuid.UUID(args.adapter)
        except ValueError:
            parser.error("expected a Vulkan adapter UUID")
    try:
        return run_checks(args)
    except OSError as error:
        print(f"Window checks failed: {error}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    sys.exit(main())
