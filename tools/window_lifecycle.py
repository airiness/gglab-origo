"""Drive and check Win32 resize, minimize, restore and close sequences."""

import math
import os
import re
import subprocess
import time
import uuid

from tools.d3d12_diagnostics import D3D12_DEBUG_ENV, D3D12_VALIDATION, d3d12_evidence
from tools.rhi_diagnostics import check_teardown
from tools.vulkan_layers import check_diagnostics, check_layers, layer_environment
from tools.win32_window import Win32Window
from tools.window_checks import (ACQUIRED, CLEANUP, OUT_OF_DATE, PRESENTED, RELEASED, SWAPCHAIN,
                                 api_calls, check_api_dump, check_releases, frame_record,
                                 lines, read_completed_frames, read_identity, read_log,
                                 read_swapchains, record_identity, require)

LIFECYCLE_CASES = ("resize-minimize-restore", "close-minimized")

# Two frame slots can be in flight while one more batch is being recorded.
MAX_COMMAND_POOLS = 3

# Hold across the original clear demo's one-second color transition.
MINIMIZED_HOLD_SECONDS = 1.25
POLL_SECONDS = 0.02
PAUSED = "Window paused: no drawable area"
RESUMED = "Window resumed"
CLOSE_REQUEST = "Window close requested: WM_CLOSE"
ESCAPE_REQUEST = "Window close requested: Escape"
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


def check_lifecycle(text, events, close_minimized, retirement, triangle=False, *, escape=False):
    initial_color, restored_color = ("triangle", "triangle") if triangle else ("red", "cyan")
    expected = ["open", "resize", "minimize"]
    if not close_minimized:
        expected.extend(("restore", "resize", "resize"))
    expected.append("close")
    require([event["event"] for event in events] == expected, "Incomplete Win32 lifecycle sequence")
    pause = lines(text, PAUSED)
    resume = lines(text, RESUMED)
    close = lines(text, ESCAPE_REQUEST if escape else CLOSE_REQUEST)
    require(len(pause) == len(close) == len(lines(text, r"Window close requested: .*")) == 1 and
            len(resume) == int(not close_minimized),
            f"Missing or duplicate window pause, resume or {'Escape' if escape else 'WM_CLOSE'} acknowledgement")
    require(pause[0].start() < (resume[0].start() if resume else close[0].start()) <= close[0].start(),
            "Window pause, resume and close were out of order")
    minimized = events[2]
    require(minimized.get("iconic") and minimized.get("pausedMilliseconds", 0) >= 1000 * MINIMIZED_HOLD_SECONDS,
            "Win32 did not remain minimized for the observation interval")
    require(events[-1].get("iconic") is close_minimized, "Close targeted the wrong window state")
    quiet_end = resume[0].start() if resume else len(text)
    quiet = text[pause[0].end():quiet_end]
    require(not lines(quiet, ACQUIRED) and not lines(quiet, PRESENTED) and not lines(quiet, CLEANUP) and
            not lines(quiet, OUT_OF_DATE) and not lines(quiet, SWAPCHAIN) and
            not lines(quiet, r"Acquire (?:out of date|deferred): .+"),
            "Host dispatched window work while paused")

    require(not lines(text[close[0].end():], r"Acquire (?:out of date|deferred): .+"),
            "Host attempted to acquire an image after close")
    frames = read_completed_frames(text)
    require(frames and all(event.position < close[0].start() and event.batch != "cleanup" for event in frames),
            "Frame work continued after close or did not settle before a window event")
    before_pause = [event for event in frames if event.position < pause[0].start()]
    require(before_pause and all(event.batch == initial_color for event in before_pause),
            f"Expected {initial_color} frames before minimizing")
    if resume:
        restored_frames = [event for event in frames if event.position > resume[0].start()]
        require(restored_frames and all(event.batch == restored_color for event in restored_frames),
                f"Restored window did not resume with {restored_color}")

    records = read_swapchains(text, "FIFO")
    if retirement == "DXGI queue tail":
        require(all((record["format"], record["image_count"]) == ("RGBA8_UNORM", "2") for record in records),
                "DXGI did not use two RGBA8_UNORM buffers")
        require(not lines(text, OUT_OF_DATE) and not lines(text, r"Acquire out of date: .+"),
                "DXGI reported an out-of-date swapchain")
    require([int(record["generation"]) for record in records] == list(range(1, len(records) + 1)),
            "Swapchain generations did not advance consecutively")
    generations = {int(record["generation"]): (int(record["width"]), int(record["height"])) for record in records}
    releases = {int(r["generation"]): r.start() for r in lines(text, RELEASED)}
    for acquire, frame in zip(lines(text, ACQUIRED), frames):
        generation = frame.image.generation
        require(generation in generations and records[generation - 1].start() < acquire.start() and
                (generation == len(records) or frame.position < records[generation].start()) and
                frame.position < releases.get(generation, len(text)) and
                frame.image.index < int(records[generation - 1]["image_count"]),
                "Acquired image is outside the current swapchain generation")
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
        require(generation in swapchains and generation not in pipelines and
                swapchains[generation].start() < pipeline.start() and
                (generation == len(swapchains) or pipeline.start() < swapchains[generation + 1].start()) and
                not any(int(acquire["generation"]) == generation and acquire.start() < pipeline.start()
                        for acquire in lines(text, ACQUIRED)),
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
    lifetimes = []
    remaining = list(destroys)
    for create, handle in zip(creates, handles):
        destroy = next((call for call in remaining if call.field("pipeline") == handle), None)
        require(destroy and create.position < destroy.position, "Pipeline destroyed before creation")
        lifetimes.append((create.position, destroy.position))
        remaining.remove(destroy)

    commands = [api_calls(text, name) for name in ("vkCmdBindPipeline", "vkCmdSetViewport",
                "vkCmdSetScissor", "vkCmdDraw", "vkQueueSubmit2")]
    require(all(len(calls) == len(frames) for calls in commands),
            "Expected one bind, viewport, scissor and DrawTriangle call per submitted frame")
    last_submit = -1
    for frame, (bind, viewport, scissor, draw, submit) in zip(frames, zip(*commands)):
        pipeline = by_generation[frame["generation"]]
        width, height = pipeline["extent"]
        start, end = lifetimes[pipeline["creation"] - 1]
        require(max(last_submit, start) < bind.position < viewport.position < scissor.position <
                draw.position < submit.position < end and
                all(call.field("commandBuffer") == submit.field("commandBuffer")
                    for call in (bind, viewport, scissor, draw)), "Unexpected DrawTriangle recording order")
        last_submit = submit.position
        require(bind.field("pipeline") == handles[pipeline["creation"] - 1] and
                bind.field("pipelineBindPoint") == "VK_PIPELINE_BIND_POINT_GRAPHICS",
                "DrawTriangle bound a different native pipeline")
        require(viewport.field("firstViewport") == scissor.field("firstScissor") == "0" and
                viewport.field("viewportCount") == scissor.field("scissorCount") == "1" and
                [float(viewport.field(field)) for field in ("x", "y", "width", "height")] ==
                [0, height, width, -height] and
                [int(scissor.field(field)) for field in ("x", "y", "width", "height")] ==
                [0, 0, width, height], "Native viewport or scissor differs from the swapchain extent")
        require([int(draw.field(field)) for field in ("vertexCount", "instanceCount",
                "firstVertex", "firstInstance")] == [3, 1, 0, 0], "Incorrect DrawTriangle parameters")
    return {"graphicsPipelineCreates": count, "graphicsPipelineDestroys": count,
            "drawCalls": len(frames)}


def check_command_pools(text):
    created = api_calls(text, "vkCreateCommandPool")
    destroyed = api_calls(text, "vkDestroyCommandPool")
    require(created and all(call.result == "VkResult VK_SUCCESS (0)" for call in created),
            "Missing or failed native command pool creation")
    live = set()
    for call in sorted(created + destroyed):
        if call.result == "void":
            handle = call.field("commandPool")
            require(handle in live, "Destroyed a command pool before creation or twice")
            live.remove(handle)
        else:
            handle = call.field("pCommandPool")
            require(handle not in live, "Reused a live command pool handle")
            live.add(handle)
    require(not live, "Missing native command pool destruction")


def check_lifecycle_api_dump(text, close_minimized, *, escape=False):
    pause = lines(text, PAUSED)[0].start()
    end = len(text) if close_minimized else lines(text, RESUMED)[0].start()
    close = lines(text, ESCAPE_REQUEST if escape else CLOSE_REQUEST)[0].start()
    for name in ("vkAcquireNextImageKHR", "vkQueueSubmit2", "vkQueuePresentKHR", "vkCreateSwapchainKHR"):
        calls = api_calls(text, name)
        require(not any(pause < call.position < end for call in calls), f"{name} was called while minimized")
        require(not any(call.position > close for call in calls), f"{name} was called after close")

    creates = api_calls(text, "vkCreateSwapchainKHR")
    destroys = api_calls(text, "vkDestroySwapchainKHR")
    records = lines(text, SWAPCHAIN)
    require(creates and len(creates) == len(destroys) == len(records),
            "Native swapchain creation or destruction count differs from the generation records")
    device, surface = creates[0].field("device"), creates[0].field("surface")
    for call, record in zip(creates, records):
        require(call.field("presentMode") == "VK_PRESENT_MODE_FIFO_KHR", "Expected native FIFO presentation")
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

def drive_window_lifecycle(command, env, log, log_path, run, timeout, desktop_pixels,
                           triangle, window_class, exit_key, escape):
    deadline = time.monotonic() + timeout
    events = run["windowEvents"] = []
    initial_color, restored_color = ("triangle", "triangle") if triangle else ("red", "cyan")
    with subprocess.Popen(command, env=env, stdout=log, stderr=subprocess.STDOUT,
                          creationflags=subprocess.CREATE_NO_WINDOW) as process:
        try:
            window = Win32Window(process.pid, window_class)

            def wait(label, predicate):
                run["windowPhase"] = label
                while time.monotonic() < deadline:
                    code = process.poll()
                    if code is not None:
                        run[exit_key] = code
                        raise ValueError(f"Host exited before {label} (exit {code})")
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
                        else:
                            expected = DESKTOP_RGB[color]
                            tolerance = [0, 0, 0]
                        extra = ((extent[0] - 8, extent[1] - 8),)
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

            wait("window creation", lambda: not window.is_minimized())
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

            run["windowPhase"] = "Escape and exit" if escape else "WM_CLOSE and exit"
            events.append({"event": "close", "iconic": window.is_minimized()})
            if escape:
                window.escape()
            else:
                window.close()
            code = process.wait(timeout=max(0, deadline - time.monotonic()))
            del run["windowPhase"]
            return code
        finally:
            if process.poll() is None:
                process.kill()
                process.wait()

def run_case(args, report, run, *, window_class, exit_key, escape=False):
    env = layer_environment(report["layerEnvironment"][run["mode"]])
    log_path = args.output / run["log"]
    command = [report["build"]["executable"], *run["arguments"]]
    with log_path.open("xb") as log:
        run[exit_key] = drive_window_lifecycle(
            command, env, log, log_path, run, args.timeout, args.desktop_pixels, args.draw_triangle,
            window_class, exit_key, escape)
    require(run[exit_key] == 0, f"Expected host exit 0, got {run[exit_key]}")
    text = read_log(log_path)
    configuration, device, retirement = read_identity(text, args.backend)
    record_identity(args, report, run, configuration, device, retirement)
    if run["mode"] == "logs":
        check_diagnostics(text)
        require("ORIGO_D3D12_VALIDATION " not in text, "Unexpected D3D12 diagnostics in log-only mode")
    elif args.backend == "d3d12":
        run["validation"] = d3d12_evidence(text)
        require(run["validation"]["status"] == "passed", run["validation"].get("error"))
    else:
        run["observedDeviceLayers"] = check_layers(text, run["mode"])
    check_teardown(text)
    close_minimized = run["case"] == "close-minimized"
    evidence = check_lifecycle(text, run["windowEvents"], close_minimized, retirement,
                               args.draw_triangle, escape=escape)
    run.update(evidence)
    if args.draw_triangle:
        run["drawTrianglePipelines"] = check_triangle_pipelines(
            text, {frame["generation"] for frame in evidence["frames"]})
    if run["mode"] == "api-dump":
        calls = check_api_dump(text, evidence["frames"], max_command_pools=MAX_COMMAND_POOLS)
        check_command_pools(text)
        calls.update(check_lifecycle_api_dump(text, close_minimized, escape=escape))
        if args.draw_triangle:
            calls.update(check_triangle_api_dump(text, evidence["frames"], run["drawTrianglePipelines"]))
        run["realVulkanCalls"] = calls


def validation_modes(backend, logs_only=False):
    if logs_only:
        return {"logs": {D3D12_DEBUG_ENV: "0"}}
    if backend == "d3d12":
        return {D3D12_VALIDATION: {D3D12_DEBUG_ENV: "1"}}
    return None  # run_suite selects Vulkan synchronization and optional API dump modes.


def parse_args(parser):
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
    return args
