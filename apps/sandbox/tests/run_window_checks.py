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
TRIANGLE_PIPELINE = (r"DrawTriangle pipeline (?P<creation>\d+) for generation (?P<generation>\d+), "
                     r"(?P<format>[^,]+), (?P<width>\d+)x(?P<height>\d+)")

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


def check_lifecycle(text, events, close_minimized, retirement, triangle=False):
    initial_color, restored_color = ("triangle", "triangle") if triangle else ("red", "cyan")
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
    require(before_pause and all(event.batch == initial_color for event in before_pause),
            f"Expected {initial_color} frames before minimizing")
    if resume:
        restored_frames = [event for event in frames if event.position > resume[0].start()]
        require(restored_frames and all(event.batch == restored_color for event in restored_frames),
                f"Restored window did not resume with {restored_color}")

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
    resized_generation = settled_generation(text[:pause[0].start()], tuple(events[1]["clientExtent"]),
                                            initial_color)
    require(resized_generation == events[1]["generation"] and resized_generation > events[0]["generation"],
            "Resized swapchain was not drawn and retired before minimize")
    if resume:
        restored = events[3]
        require(restored.get("iconic") is False and restored["clientExtent"] == events[1]["clientExtent"] and
                restored["generation"] > resized_generation and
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
    require(settled_generation(text, tuple(last["clientExtent"]),
                               restored_color if resume else initial_color) == last["generation"],
            "An old swapchain generation remained pending at close")
    return {"frames": [frame_record(image, value, batch) for _, image, value, batch in frames],
            "swapchainGenerations": [{"generation": int(record["generation"]), "extent": [int(record["width"]), int(record["height"])]}
                                     for record in records],
            "generationReleases": check_releases(text, retirement, old_in_run=True, before=close[0].start()),
            "closeAcknowledged": True}


def check_triangle_pipelines(text, generations):
    swapchains = {int(record["generation"]): record for record in lines(text, SWAPCHAIN)}
    previous_format = None
    creation = 0
    pipelines = {}
    for pipeline in lines(text, TRIANGLE_PIPELINE):
        generation = int(pipeline["generation"])
        require(generation in swapchains and generation not in pipelines,
                "Unexpected DrawTriangle pipeline generation")
        swapchain = swapchains[generation]
        require(all(pipeline[field] == swapchain[field] for field in ("format", "width", "height")),
                "DrawTriangle pipeline format or raster extent differs from the swapchain")
        if pipeline["format"] != previous_format:
            creation += 1
            previous_format = pipeline["format"]
        require(int(pipeline["creation"]) == creation,
                "DrawTriangle recreated its pipeline for a compatible swapchain")
        pipelines[generation] = {"generation": generation, "creation": creation,
                                 "format": pipeline["format"],
                                 "extent": [int(pipeline["width"]), int(pipeline["height"])]}
    require(pipelines.keys() >= generations, "A presented generation is missing its DrawTriangle pipeline")
    return list(pipelines.values())


def check_triangle_api_dump(text, frames, pipelines):
    creates = api_calls(text, "vkCreateGraphicsPipelines")
    destroys = api_calls(text, "vkDestroyPipeline")
    by_generation = {record["generation"]: record for record in pipelines}
    count = max(record["creation"] for record in pipelines)
    require(len(creates) == len(destroys) == count and
            all(call.result == "VkResult VK_SUCCESS (0)" and call.field("createInfoCount") == "1"
                for call in creates), "Native graphics pipeline creations differ from the host records")
    handles = [call.field("pPipelines[0]") for call in creates]
    require(sorted(call.field("pipeline") for call in destroys) == sorted(handles),
            "Native DrawTriangle pipeline retirement differs from creation")

    commands = [api_calls(text, name) for name in ("vkCmdBindPipeline", "vkCmdSetViewport",
                "vkCmdSetScissor", "vkCmdDraw", "vkQueueSubmit2")]
    require(all(len(calls) == len(frames) for calls in commands),
            "Expected one bind, viewport, scissor and DrawTriangle call per submitted frame")
    for frame, (bind, viewport, scissor, draw, submit) in zip(frames, zip(*commands)):
        pipeline = by_generation[frame["generation"]]
        width, height = pipeline["extent"]
        require(bind.position < viewport.position < scissor.position < draw.position < submit.position and
                all(call.field("commandBuffer") == submit.field("commandBuffer")
                    for call in (bind, viewport, scissor, draw)), "Unexpected DrawTriangle recording order")
        require(bind.field("pipeline") == handles[pipeline["creation"] - 1] and
                bind.field("pipelineBindPoint") == "VK_PIPELINE_BIND_POINT_GRAPHICS",
                "DrawTriangle bound a different native pipeline")
        require([float(viewport.field(field)) for field in ("x", "y", "width", "height")] ==
                [0, height, width, -height] and
                [int(scissor.field(field)) for field in ("x", "y", "width", "height")] ==
                [0, 0, width, height], "Native viewport or scissor differs from the swapchain extent")
        require([int(draw.field(field)) for field in ("vertexCount", "instanceCount",
                "firstVertex", "firstInstance")] == [3, 1, 0, 0], "Incorrect DrawTriangle parameters")
    return {"graphicsPipelineCreates": count, "graphicsPipelineDestroys": count,
            "drawCalls": len(frames)}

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

def drive_window_lifecycle(command, env, log, log_path, run, timeout, desktop_pixels=False,
                           triangle=False):
    deadline = time.monotonic() + timeout
    events = run["windowEvents"] = []
    initial_color, restored_color = ("triangle", "triangle") if triangle else ("red", "cyan")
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
                    text = read_log(log_path)
                    generation = settled_generation(text, extent, color, previous)
                    if generation and desktop_pixels:
                        if triangle:
                            record = next(r for r in lines(text, SWAPCHAIN)
                                          if int(r["generation"]) == generation)
                            require(record["format"] in ("RGBA8_UNORM", "BGRA8_UNORM",
                                                         "RGBA8_SRGB", "BGRA8_SRGB"),
                                    "Unexpected color attachment format")
                            expected = [0, 188 if record["format"].endswith("_SRGB") else 128, 255]
                            tolerance = [1, 1, 1]
                            extra = ((extent[0] - 8, extent[1] - 8),)
                        else:
                            expected = DESKTOP_RGB[color]
                            tolerance = [0, 0, 0]
                            extra = ()
                        samples = window.desktop_pixels(extra)
                        event["desktopPixels"] = {"expectedRGB": expected, "toleranceRGB": tolerance,
                                                  "samples": samples}
                        if not samples or any(abs(actual - wanted) > error for sample in samples
                                              for actual, wanted, error in zip(sample["rgb"], expected, tolerance)):
                            return None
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
            generation = await_frame(start, initial, initial_color, 0)
            width, height = initial
            resized = (width + 112, height + 88)
            generation = resize(resized, initial_color, generation)

            minimized = {"event": "minimize"}
            events.append(minimized)
            window.minimize()
            wait("minimize acknowledgement", lambda: window.is_minimized() and PAUSED in read_log(log_path))
            minimized["iconic"] = True
            if not triangle:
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
                generation = await_frame(restored, resized, restored_color, generation)
                generation = resize((width - 96, height - 24), restored_color, generation)
                resize((width + 48, height + 56), restored_color, generation)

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
            command, env, log, log_path, run, args.timeout, args.desktop_pixels, args.draw_triangle)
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
    evidence = check_lifecycle(text, run["windowEvents"], close_minimized, retirement,
                               args.draw_triangle)
    run.update(evidence)
    if args.draw_triangle:
        run["drawTrianglePipelines"] = check_triangle_pipelines(
            text, {frame["generation"] for frame in evidence["frames"]})
    if run["mode"] == "api-dump":
        calls = check_api_dump(text, evidence["frames"], max_command_pools=MAX_COMMAND_POOLS)
        calls.update(check_lifecycle_api_dump(text, close_minimized))
        if args.draw_triangle:
            calls.update(check_triangle_api_dump(text, evidence["frames"], run["drawTrianglePipelines"]))
        run["realVulkanCalls"] = calls


def run_checks(args):
    adapter = ["--adapter", str(args.adapter)] if args.adapter else []
    backend = ["--backend", "d3d12"] if args.backend == "d3d12" else []
    layer_environments = {D3D12_VALIDATION: {D3D12_DEBUG_ENV: "1"}} if backend else None
    scene = "--draw-triangle" if args.draw_triangle else "--window"
    cases = {name: {"arguments": [scene, "--background", *backend, *adapter],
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
    parser.add_argument("--draw-triangle", action="store_true",
                        help="run the DrawTriangle sample through the window lifecycle")
    parser.add_argument("--desktop-pixels", action="store_true",
                        help="check the visible client pixels on the composed desktop")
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
