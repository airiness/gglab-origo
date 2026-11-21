"""Run the sandbox's Win32 lifecycle, cancellation, rebuild chain and injected window fault checks."""

import argparse
import hashlib
import json
import math
import os
from pathlib import Path
import re
import subprocess
import sys
import tempfile
import time
from typing import NamedTuple, Optional
import uuid

ROOT = Path(__file__).resolve().parents[3]
if not __package__:  # Allow direct execution as well as python -m.
    sys.path.insert(0, str(ROOT))

from apps.sandbox.tests.win32_sandbox_window import SandboxWindow
from apps.sandbox.tools.vulkan_layers import check_layers, layer_environment, layer_settings


DEFAULT_SANDBOX = ROOT / "build/windows-vs2026-x64/Develop/origo-sandbox.exe"


class Fault(NamedTuple):
    """A fault on the second frame's native call. Retried calls use the following call numbers."""
    operation: str
    context: str
    backend_code: int
    attempts: int
    submitted: int
    confirmed: int
    # The line that ends a test that gives up, and the swapchain shutdown diagnostic it leads to.
    stop: Optional[str] = None
    diagnostic: Optional[str] = None
    diagnostic_code: Optional[int] = None
    shutdown_simulations: tuple = ()

    @property
    def exit_code(self):
        return int(self.confirmed < 2)


FAULTS = {
    "submit-not-enqueued": Fault("vkQueueSubmit2", "swapchain frame", -1, 1, 2, 2),
    "cleanup-not-enqueued": Fault("vkQueueSubmit2", "swapchain image return", -1, 1, 2, 2),
    "cleanup-exhausted": Fault("vkQueueSubmit2", "swapchain image return", -1, 2, 1, 1,
                               "Fault test gave up returning the image after 2 attempts",
                               "swapchain shutdown: an acquired image was never returned"),
    "present-not-enqueued": Fault("vkQueuePresentKHR", "swapchain present", -1, 1, 2, 2),
    "cleanup-present-not-enqueued": Fault("vkQueuePresentKHR", "swapchain present", -1, 1, 2, 2),
    "wait-timeout": Fault("vkWaitSemaphores", "graphics timeline", 2, 1, 2, 2),
    "wait-exhausted": Fault("vkWaitSemaphores", "graphics timeline", 2, 2, 2, 1,
                            "Fault test gave up waiting after 2 timeouts",
                            "vkWaitSemaphores: swapchain shutdown: graphics timeline", 2,
                            (("vkWaitSemaphores", "swapchain shutdown", "2", "1", "2"),)),
    "device-lost": Fault("vkQueueSubmit2", "swapchain frame", -4, 1, 1, 1,
                         "Fault test stopped: the device fault blocks further acquire and begin",
                         "vkQueueSubmit2: swapchain frame", -4),
}
CLEANUP_FAULTS = ("cleanup-not-enqueued", "cleanup-exhausted", "cleanup-present-not-enqueued")
CASES = {f"cancel-{point}-{after}": ("--test-cancel", point, after)
         for point in ("acquire", "record") for after in ("continue", "rebuild", "close")}
SHUTDOWN_FAULTS = {"shutdown-wait-timeout": ("vkWaitSemaphores", 2),
                   "shutdown-device-lost": ("vkDeviceWaitIdle", -4)}
CASES.update((name, ("--test-fault", name)) for name in (*FAULTS, *SHUTDOWN_FAULTS))
REBUILD_CHAIN_CASES = {"rebuild-chain-fifo": "fifo", "rebuild-chain-mailbox": "mailbox"}
CASES.update((name, ("--test-rebuild-chain", mode)) for name, mode in REBUILD_CHAIN_CASES.items())
LIFECYCLE_CASES = ("resize-minimize-restore", "close-minimized")
CASES.update((name, ("--background",)) for name in LIFECYCLE_CASES)

# Hold longer than the sandbox's red-to-cyan timer so inactivity is not just an idle frame loop.
MINIMIZED_HOLD_SECONDS = 1.25
POLL_SECONDS = 0.02
PAUSED = "Window paused: no drawable area"
RESUMED = "Window resumed"
CLOSE_REQUEST = "Window close requested: WM_CLOSE"
ACQUIRED = (r"Acquired window image: acquisition (\d+), generation (\d+), image (\d+)")
CLEANUP = (r"cleanup: acquisition (\d+), generation (\d+), image (\d+), graphics timeline (\d+), "
           r"present (accepted|suboptimal|out of date)")
PRESENTED = r"Presented (red|cyan): image (\d+), graphics timeline (\d+), generation (\d+), acquisition (\d+)"
# The presentation engine took the image back without showing it.
OUT_OF_DATE = (r"Present out of date \((red|cyan)\): image (\d+), graphics timeline (\d+), generation (\d+), "
               r"acquisition (\d+)")
SWAPCHAIN = r"Swapchain generation (\d+): (\d+)x(\d+), ([^,]+), (\d+) images, (FIFO|MAILBOX)"
RELEASED = r"Released swapchain generation (\d+): (present fences|reacquire proof|no queued present|shutdown)"
SIMULATION = (r"\[simulation\] (vk\w+): (.+) at timeline (\d+), call (\d+); "
              r"skipped Vulkan call \(VkResult (-?\d+)\)")
REBUILD_CHAIN = "Rebuild chain test: generations 1 and 2 presented once before rebuilding to generation 3"
MAILBOX_NEEDS_PRESENT_FENCES = ("create swapchain: MAILBOX needs present fences to release old "
                               "generations, and this device has none")
MAILBOX_SURFACE_UNSUPPORTED = "create swapchain: the surface does not support MAILBOX"
# The sandbox records with two frame slots, so at most one more batch is being recorded.
MAX_COMMAND_POOLS = 3


def require(condition, message):
    if not condition:
        raise ValueError(message)


def lines(text, pattern):
    return list(re.finditer(f"^{pattern}$", text, re.MULTILINE))


def read_identity(text):
    def one(pattern, field):
        found = lines(text, pattern)
        require(len(found) == 1, f"Expected one {field} record")
        return found[0].groups()

    name, device_uuid = one(r"Selected adapter: (.+) \(([0-9a-fA-F-]{36})\)", "selected adapter")
    configuration, = one(r"Build configuration: (.+)", "build configuration")
    api, = one(r"Vulkan API: (\d+\.\d+\.\d+)", "Vulkan API")
    driver_version, = one(r"Driver version \(raw\): (\d+)", "driver version")
    driver = lines(text, r"Driver: (.+)")
    family, = one(r"Graphics/present queue family: (\d+)", "graphics/present queue family")
    retirement, = one(r"Swapchain retirement: (.+)", "swapchain retirement")
    require(retirement.startswith("base WSI (") or
            retirement in ("VK_EXT_swapchain_maintenance1 present fences",
                           "VK_KHR_swapchain_maintenance1 present fences"),
            f"Unrecognized swapchain retirement path: {retirement}")
    device = {"name": name, "uuid": str(uuid.UUID(device_uuid)), "apiVersion": api,
              "driverVersionRaw": int(driver_version), "driver": driver[0][1] if driver else None,
              "graphicsPresentQueueFamily": int(family)}
    return configuration, device, retirement


def read_acquisitions(text):
    images = [tuple(map(int, match.groups())) for match in lines(text, ACQUIRED)]
    require(images and [image[0] for image in images] == sorted({image[0] for image in images}),
            "Acquisition identifiers are missing, duplicated or out of order")
    return images


def read_presentations(text):
    events = []
    for match in lines(text, CLEANUP):
        acquisition, generation, index, value = map(int, match.groups()[:4])
        require(match[5] in ("accepted", "suboptimal"), "Cleanup present did not return an image")
        events.append((match.start(), (acquisition, generation, index), value, "cleanup"))
    for match in lines(text, PRESENTED) + lines(text, OUT_OF_DATE):
        index, value, generation, acquisition = map(int, match.groups()[1:])
        events.append((match.start(), (acquisition, generation, index), value, match[1]))
    return sorted(events)


def frame_record(image, value, color):
    acquisition, generation, index = image
    return {"acquisition": acquisition, "generation": generation, "imageIndex": index,
            "graphicsTimelineValue": value, "batch": color}


def read_completed_frames(text):
    acquisitions = read_acquisitions(text)
    presentations = read_presentations(text)
    require([event[1] for event in presentations] == acquisitions,
            "Each acquired image must have one matching cleanup or present in acquire order")
    require([event[2] for event in presentations] == list(range(1, len(acquisitions) + 1)),
            "Graphics timeline did not advance once per returned image")
    acquire_records = lines(text, ACQUIRED)
    for i, event in enumerate(presentations):
        require(acquire_records[i].start() < event[0] and
                (i + 1 == len(acquisitions) or event[0] < acquire_records[i + 1].start()),
                "Image was not returned between its acquire and the next acquire")
    return presentations


def read_releases(text):
    released = lines(text, RELEASED)
    numbers = [int(match[1]) for match in released]
    require(len(set(numbers)) == len(numbers), "A swapchain generation was released twice")
    return {number: match for number, match in zip(numbers, released)}


def check_releases(text, retirement, old_in_run=False, before=None):
    """Each generation is released once, by the device's path, and the current one at shutdown."""
    records = lines(text, SWAPCHAIN)
    created = {int(record[1]): record.start() for record in records}
    released = read_releases(text)
    require(sorted(released) == sorted(created), "Each swapchain generation must be released exactly once")
    proof = "reacquire proof" if retirement.startswith("base WSI (") else "present fences"
    current = max(created, default=0)
    for generation, match in released.items():
        reason = match[2]
        require(reason in (proof, "no queued present", "shutdown"),
                f"Generation {generation} was released by {reason} on a {retirement} device")
        require(created[generation] < match.start(), "A generation was released before it was created")
        if generation == current:
            require(reason == "shutdown", "The current generation was released before shutdown")
        elif old_in_run:
            require(reason != "shutdown" and (before is None or match.start() < before),
                    f"Old generation {generation} was not released while the window still presented")
    return [{"generation": generation, "release": released[generation][2]} for generation in sorted(released)]


def check_cancellation(text, point, after, retirement):
    presentations = read_completed_frames(text)
    generations = lines(text, SWAPCHAIN)
    require(generations and int(generations[0][1]) == 1 and int(generations[0][5]) > 0,
            "Missing initial swapchain geometry")
    expected = 2 * int(generations[0][5]) + 2 if after == "continue" else 1
    passed = lines(text, r"Window cancellation test passed: (\d+) cleanup submissions")
    require(len(passed) == 1 and int(passed[0][1]) == expected, "Unexpected cancellation test result")
    batches = [event[3] for event in presentations]
    require(batches.count("cleanup") == expected and batches[:expected] == ["cleanup"] * expected,
            "Cleanup did not run before the clear sequence or had an unexpected count")

    recorded = lines(text, r"Cancel test after record: returning the image with the recorded list")
    acquire_only = lines(text, r"Cancel test after acquire: no command list recorded")
    returns, other = (recorded, acquire_only) if point == "record" else (acquire_only, recorded)
    require(len(returns) == expected and not other, "The cancellation did not take the requested return path")
    acquires = lines(text, ACQUIRED)
    for acquire, announced, event in zip(acquires, returns, presentations):
        require(acquire.start() < announced.start() < event[0],
                "An image return was not announced between its acquire and its cleanup present")

    require(presentations[expected - 1][0] < passed[0].start() and
            (len(presentations) == expected or passed[0].start() < presentations[expected][0]),
            "Cancellation test did not complete before the follow-up")
    if after == "close":
        require(len(generations) == 1 and len(presentations) == expected,
                "Close test drew or rebuilt after cleanup")
    else:
        colors = batches[expected:]
        require(colors and colors[0] == "red" and "cyan" in colors and "red" not in colors[colors.index("cyan"):],
                "The red then cyan sequence did not run after cleanup")
        if after == "rebuild":
            require(len(generations) > 1 and int(generations[1][1]) == 2 and
                    presentations[0][0] < generations[1].start() < presentations[expected][0] and
                    presentations[0][1][1] == 1 and presentations[expected][1][1] == 2,
                    "Replacement did not follow cleanup on the previous generation")
    return {"frames": [frame_record(image, value, batch) for _, image, value, batch in presentations],
            "cleanupCount": expected,
            "generationReleases": check_releases(text, retirement, old_in_run=after == "rebuild")}


def settled_generation(text, extent, color, previous=0):
    """The latest generation presented `color` at `extent` and every older one was released."""
    generations = lines(text, SWAPCHAIN)
    if not generations:
        return None
    latest = generations[-1]
    generation = int(latest[1])
    if generation <= previous or (int(latest[2]), int(latest[3])) != extent:
        return None
    tail = text[latest.end():]
    if not any(match[1] == color and int(match[4]) == generation for match in lines(tail, PRESENTED)):
        return None
    released = {int(match[1]) for match in lines(text, RELEASED) if match[2] != "shutdown"}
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
    require(frames and all(event[0] < close[0].start() and event[3] != "cleanup" for event in frames),
            "Frame work continued after WM_CLOSE or did not settle before a window event")
    before_pause = [event for event in frames if event[0] < pause[0].start()]
    require(before_pause and all(event[3] == "red" for event in before_pause),
            "Window was not minimized before the scheduled cyan frame")
    if resume:
        restored_frames = [event for event in frames if event[0] > resume[0].start()]
        require(restored_frames and all(event[3] == "cyan" for event in restored_frames),
                "Restored window did not resume with the scheduled cyan frame")

    records = lines(text, SWAPCHAIN)
    require([int(record[1]) for record in records] == list(range(1, len(records) + 1)),
            "Swapchain generations did not advance consecutively")
    generations = {int(record[1]): (int(record[2]), int(record[3])) for record in records}
    red_generation = settled_generation(text[:pause[0].start()], tuple(events[1]["clientExtent"]), "red")
    require(red_generation == events[1]["generation"] and red_generation > events[0]["generation"],
            "Resized swapchain was not drawn and retired before minimize")
    if resume:
        restored = events[3]
        require(restored.get("iconic") is False and restored["clientExtent"] == events[1]["clientExtent"] and
                restored["generation"] > red_generation and
                any(int(record[1]) == restored["generation"] and record.start() > resume[0].start()
                    for record in records), "Restore did not replace the swapchain at its previous client extent")
    drawn_generations = {event[1][1] for event in frames}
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
            "swapchainGenerations": [{"generation": int(record[1]), "extent": [int(record[2]), int(record[3])]}
                                     for record in records],
            "generationReleases": check_releases(text, retirement, old_in_run=True, before=close[0].start()),
            "closeAcknowledged": True}


def simulation_record(match):
    return {"operation": match[1], "context": match[2], "timelineValue": int(match[3]), "call": int(match[4]),
            "backendCode": int(match[5]), "vulkanCallSkipped": True}


def check_fault(text, case, fault):
    images = read_acquisitions(text)
    require(len(images) == 2, "Expected exactly a warm-up acquire and a fault target acquire")
    simulation = lines(text, SIMULATION)
    target = simulation[:fault.attempts]
    require([match.groups() for match in simulation] ==
            [(fault.operation, fault.context, "2", str(call), str(fault.backend_code))
             for call in range(2, fault.attempts + 2)] + list(fault.shutdown_simulations),
            "Injected operation, call number, timeline value or native result differs from the case")
    submitted = lines(text, r"Fault test: submitted timeline (\d+); present accepted")
    confirmed = lines(text, r"Fault test: confirmed timeline (\d+)")
    require([int(match[1]) for match in submitted] == list(range(1, fault.submitted + 1)) and
            [int(match[1]) for match in confirmed] == list(range(1, fault.confirmed + 1)),
            "Unexpected submitted or confirmed timeline points in the fault test")
    require(submitted[0].start() < confirmed[0].start() < target[0].start(),
            "Fault was not preceded by a confirmed warm-up frame")
    if fault.submitted == 2:
        if fault.operation == "vkWaitSemaphores":
            require(submitted[1].start() < target[0].start(), "Wait fault preceded submit")
        else:
            require(target[-1].start() < submitted[1].start(), "Fault was reported after recovery")
    if fault.confirmed == 2:
        require(max(submitted[1].start(), target[-1].start()) < confirmed[1].start(),
                "Target completion was reported before submission or fault injection")

    recovered = lines(text, "Window fault test recovered")
    stopped = lines(text, re.escape(fault.stop)) if fault.stop else []
    require((len(recovered), len(stopped)) == ((0, 1) if fault.exit_code else (1, 0)),
            "Fault test did not report the expected recovery or stop")
    evidence = {"simulations": [simulation_record(match) for match in simulation],
                "confirmedTimelineValue": fault.confirmed}
    if fault.exit_code:
        acquisition, generation, index = images[1]
        unreturned = (f"unreturned acquisition {acquisition} (generation {generation}, image {index}, acquired)"
                      if fault.submitted == 1 else "no unreturned image")
        code = "" if fault.diagnostic_code is None else f" (VkResult {fault.diagnostic_code})"
        diagnostic = (f"{fault.diagnostic}; last submitted timeline {fault.submitted}, "
                      f"last confirmed timeline {fault.confirmed}; {unreturned}{code}")
        error = lines(text, re.escape(diagnostic))
        require(len(error) == 1 and stopped[0].start() < error[0].start(),
                "Shutdown diagnostic is missing the fault, the last points or the unreturned image")
        evidence["shutdownDiagnostic"] = error[0][0]
        evidence["unreturnedAcquisition"] = (
            {"acquisition": acquisition, "generation": generation, "imageIndex": index}
            if fault.submitted == 1 else None)
        evidence["lastSubmittedTimelineValue"] = fault.submitted
    else:
        require(confirmed[-1].start() < recovered[0].start(), "Recovery was reported before completion")

    second = "cleanup" if case in CLEANUP_FAULTS else "cyan"
    presentations = read_presentations(text)
    require([(event[1], event[2], event[3]) for event in presentations] ==
            [(images[0], 1, "red"), (images[1], 2, second)][:fault.submitted],
            "Unexpected presentations in the fault test")
    evidence["frames"] = [frame_record(image, value, batch) for _, image, value, batch in presentations]
    return evidence


def check_shutdown_fault(text, case):
    events = read_completed_frames(text)
    colors = [event[3] for event in events]
    require(colors and colors[0] == "red" and colors[-1] == "cyan" and
            "red" not in colors[colors.index("cyan"):], "Shutdown fault requires the normal red then cyan frames")
    operation, code = SHUTDOWN_FAULTS[case]
    last = events[-1][2]
    simulation = lines(text, SIMULATION)
    require(len(simulation) == 1 and
            simulation[0].groups() == (operation, "swapchain shutdown", str(last), "1", str(code)) and
            events[-1][0] < simulation[0].start(), "Expected the fault only during the swapchain's final drain")
    message = {"vkWaitSemaphores": "graphics timeline", "vkDeviceWaitIdle": "device idle"}[operation]
    error = lines(text, rf"{operation}: swapchain shutdown: {message}; last submitted timeline {last}, "
                        rf"last confirmed timeline (\d+); no unreturned image \(VkResult {code}\)")
    require(len(error) == 1 and error[0].start() > simulation[0].start(), "Missing final drain failure diagnostic")
    confirmed = int(error[0][1])
    # A timed-out wait confirms nothing new; a device-idle failure follows a successful timeline wait.
    require(confirmed < last if operation == "vkWaitSemaphores" else confirmed == last,
            "The final drain reported an unexpected confirmed point")
    return {"frames": [frame_record(image, value, batch) for _, image, value, batch in events],
            "shutdownDiagnostic": error[0][0], "lastSubmittedTimelineValue": last,
            "confirmedTimelineValue": confirmed, "simulations": [simulation_record(simulation[0])]}


def expected_mailbox_rejection(text, retirement):
    if retirement.startswith("base WSI ("):
        return MAILBOX_NEEDS_PRESENT_FENCES
    if lines(text, re.escape(MAILBOX_SURFACE_UNSUPPORTED)):
        return MAILBOX_SURFACE_UNSUPPORTED
    return None


def check_rebuild_chain(text, mode, retirement):
    records = lines(text, SWAPCHAIN)
    base_wsi = retirement.startswith("base WSI (")
    rejection = expected_mailbox_rejection(text, retirement) if mode == "mailbox" else None
    if rejection is not None:
        require(len(lines(text, re.escape(rejection))) == 1 and not records and not lines(text, ACQUIRED),
                "Unsupported MAILBOX was not rejected at swapchain creation")
        return {"mailboxRejected": True, "frames": []}
    require(len(records) >= 3 and [int(record[1]) for record in records] == list(range(1, len(records) + 1)) and
            all(record[6] == mode.upper() for record in records),
            "The chain did not create consecutive generations with the requested present mode")
    frames = read_completed_frames(text)
    chain = lines(text, re.escape(REBUILD_CHAIN))
    require(len(chain) == 1 and records[2].start() < chain[0].start(), "Missing rebuild chain report")
    for generation in (1, 2):
        segment = text[records[generation - 1].end():records[generation].start()]
        presented = lines(segment, PRESENTED)
        require(len(lines(segment, ACQUIRED)) == 1 and len(presented) == 1 and int(presented[0][4]) == generation,
                f"Generation {generation} was not presented exactly once before its replacement")
    after = [event[3] for event in frames if event[0] > chain[0].start()]
    require(after and after[0] == "red" and after[-1] == "cyan", "The red then cyan frames did not follow the chain")

    released = read_releases(text)
    third = [match for match in lines(text, PRESENTED) if int(match[4]) == 3]
    require(third and all(generation in released for generation in (1, 2)),
            "Generation 3 did not present or an old generation was never released")
    if base_wsi:
        # Neither old generation was acquired again, so only generation 3 can prove their presents done.
        require(all(released[generation][2] == "reacquire proof" and
                    released[generation].start() > third[0].start() for generation in (1, 2)),
                "Base WSI did not release generations 1 and 2 by reacquire proof after generation 3 presented")
    else:
        require(all(released[generation][2] == "present fences" for generation in (1, 2)),
                "Generations 1 and 2 were not released by their present fences")
    return {"mailboxRejected": False,
            "frames": [frame_record(image, value, batch) for _, image, value, batch in frames],
            "generationReleases": check_releases(text, retirement, old_in_run=True)}


class ApiCall(NamedTuple):
    position: int
    result: str
    body: str

    def fields(self, name):
        return re.findall(rf"^\s*{re.escape(name)}:\s+[^\n=]*=\s+([^\s:]+)", self.body, re.MULTILINE)

    def field(self, name):
        values = self.fields(name)
        require(len(values) == 1, f"Expected one API dump field: {name}")
        return values[0]


def api_calls(text, name):
    pattern = rf"^{name}\([^\n]*\) returns ([^:\n]+):\n((?:[ \t]+[^\n]+\n)*)"
    return [ApiCall(match.start(), match[1], match[2]) for match in re.finditer(pattern, text, re.MULTILINE)]


def check_api_dump(text, frames, fault):
    acquire_calls = api_calls(text, "vkAcquireNextImageKHR")
    accepted = ("VkResult VK_SUCCESS (0)", "VkResult VK_SUBOPTIMAL_KHR (1000001003)")
    out_of_date = "VkResult VK_ERROR_OUT_OF_DATE_KHR (-1000001004)"
    acquired = [call for call in acquire_calls if call.result in accepted]
    submits = api_calls(text, "vkQueueSubmit2")
    presents = api_calls(text, "vkQueuePresentKHR")
    waits = api_calls(text, "vkWaitSemaphores")
    renders = api_calls(text, "vkCmdBeginRendering")
    resets = api_calls(text, "vkResetCommandPool")
    pools = api_calls(text, "vkCreateCommandPool")
    require(len(acquired) == len(lines(text, ACQUIRED)) and len(submits) == len(presents) == len(frames),
            "Real acquire, submit or present count differs from the reported window work")
    require(all(call.result == accepted[0] for call in submits + waits) and
            all(call.result in (*accepted, out_of_date) for call in presents), "A real submit, present or wait failed")
    require(all(call in acquired or call.result in ("VkResult VK_NOT_READY (1)", "VkResult VK_TIMEOUT (2)", out_of_date)
                for call in acquire_calls), "An unexpected real acquire failure occurred")
    require(len(pools) <= MAX_COMMAND_POOLS,
            f"Created {len(pools)} command pools; two frame slots bound them to {MAX_COMMAND_POOLS}")

    colors = {"red": [1, 0, 0, 1], "cyan": [0, 1, 1, 1], "cleanup": [0, 0, 0, 1]}
    timeline = None
    for i, (image, submit, present, frame) in enumerate(zip(acquired, submits, presents, frames)):
        value = str(frame["graphicsTimelineValue"])
        require(image.position < submit.position < present.position and
                (i + 1 == len(acquired) or present.position < acquired[i + 1].position),
                "Vulkan did not acquire, submit and present the frame in order")
        require(submit.field("submitCount") == "1" and submit.field("commandBufferInfoCount") == "1" and
                submit.field("waitSemaphoreInfoCount") == "1" and submit.field("signalSemaphoreInfoCount") == "2",
                "The frame did not use a single graphics batch with acquire, timeline and present sync")
        semaphores = submit.fields("semaphore")
        require(len(semaphores) == 3 and submit.fields("value") == ["0", value, "0"] and
                semaphores[0] == image.field("semaphore") and semaphores[2] == present.field("pWaitSemaphores[0]"),
                "Acquire, timeline or present semaphore differs from the submitted batch")
        if timeline is None:
            timeline = semaphores[1]
        require(timeline == semaphores[1] and image.field("swapchain") == present.field("pSwapchains[0]") and
                image.field("pImageIndex") == present.field("pImageIndices[0]") == str(frame["imageIndex"]),
                "The batch used a different timeline or returned the wrong swapchain image")
        commands = submit.field("commandBuffer")
        recording = [call for call in renders if image.position < call.position < submit.position and
                     call.field("commandBuffer") == commands]
        require(recording and [float(recording[-1].field(f"float32[{c}]")) for c in range(4)] ==
                colors[frame["batch"]], "The submitted command buffer recorded the wrong clear (or was not recorded)")
        # An image return replaces the list's commands; the pool reset discards the earlier recording.
        require(all(any(earlier.position < reset.position < later.position for reset in resets)
                    for earlier, later in zip(recording, recording[1:])),
                "A replaced recording was not reset before it was recorded again")

    waited = [int(call.field("pValues[0]")) for call in waits]
    for call, value in zip(waits, waited):
        require(1 <= value <= len(submits) and call.field("pSemaphores[0]") == timeline and
                submits[value - 1].position < call.position,
                "Vulkan waited for a timeline value that was not submitted")
    if fault:
        require(len(acquire_calls) == 2, "Unexpected real acquires in the fault test")
        end = lines(text, re.escape(fault.stop) if fault.stop else "Window fault test recovered")[0].start()
        during = [value for call, value in zip(waits, waited) if call.position < end]
        after = [value for call, value in zip(waits, waited) if call.position > end]
        # Shutdown always waits for the last submitted point, even when it is already confirmed.
        require(during == list(range(1, fault.confirmed + 1)) and after and
                all(value == fault.submitted for value in after), "Unexpected real waits in the fault test")
        confirmed = lines(text, r"Fault test: confirmed timeline (\d+)")
        require(all(call.position < record.start() for call, record in zip(waits, confirmed)),
                "A reported completion preceded its real wait")
        simulations = lines(text, SIMULATION)[:fault.attempts]
        operation = {"vkQueueSubmit2": submits, "vkQueuePresentKHR": presents, "vkWaitSemaphores": waits}[fault.operation]
        if len(operation) >= 2:
            require(simulations[-1].start() < operation[1].position,
                    "The real fault target call preceded its simulated attempt")
        if fault.confirmed == 1 and fault.submitted == 2:
            require(end < waits[1].position and "vkResetCommandPool(" not in text[simulations[0].start():],
                    "Wait exhaustion did not defer the real wait to teardown or reused a frame slot")
    else:
        for i, (present, frame) in enumerate(zip(presents, frames)):
            if frame["batch"] == "cleanup":
                value = frame["graphicsTimelineValue"]
                deadline = acquired[i + 1].position if i + 1 < len(acquired) else len(text)
                require(any(point == value and present.position < call.position < deadline
                            for point, call in zip(waited, waits)),
                        "Cleanup was not waited on before acquiring the next image")
    return {"acquireCalls": len(acquire_calls), "successfulAcquires": len(acquired),
            "submitCalls": len(submits), "presentCalls": len(presents), "commandPools": len(pools),
            "waitedTimelineValues": waited}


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
        require((call.field("width"), call.field("height")) == (record[2], record[3]) and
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


def read_log(path):
    return "\n".join(path.read_text(encoding="utf-8", errors="replace").splitlines()) + "\n"


def drive_window_lifecycle(command, env, log, log_path, run, timeout):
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
                    return settled_generation(read_log(log_path), extent, color, previous)

                generation = wait(f"{event['event']} frame at {extent[0]}x{extent[1]}", ready)
                event.update(clientExtent=list(window.client_extent()), generation=generation, iconic=False)
                return generation

            def resize(extent, color, previous):
                event = {"event": "resize", "requestedClientExtent": list(extent)}
                events.append(event)
                window.resize(*extent)
                return await_frame(event, extent, color, previous)

            wait("sandbox window creation", lambda: not window.is_minimized())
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
            require(not any(match[1] == "cyan" for match in lines(read_log(log_path), PRESENTED)),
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
    case = run["case"]
    lifecycle = case in LIFECYCLE_CASES
    with log_path.open("xb") as log:
        if lifecycle:
            exit_code = drive_window_lifecycle(command, env, log, log_path, run, args.timeout)
        else:
            result = subprocess.run(command, env=env, stdout=log, stderr=subprocess.STDOUT, timeout=args.timeout)
            exit_code = result.returncode
    run["sandboxExitCode"] = exit_code
    text = read_log(log_path)
    configuration, device, retirement = read_identity(text)
    run.update(configuration=configuration, deviceUuid=device["uuid"], swapchainRetirement=retirement)
    if run["expectedSandboxExitCode"] is None:
        run["expectedSandboxExitCode"] = int(expected_mailbox_rejection(text, retirement) is not None)
    require(exit_code == run["expectedSandboxExitCode"],
            f"Expected sandbox exit {run['expectedSandboxExitCode']}, got {exit_code}")
    require(not args.adapter or device["uuid"] == str(args.adapter), "Sandbox selected a different adapter")
    require(report["build"].setdefault("configuration", configuration) == configuration and
            report.setdefault("device", device) == device and report.setdefault("swapchainRetirement", retirement) == retirement,
            "Device, build configuration or swapchain retirement path changed across cases")
    run["observedDeviceLayers"] = check_layers(text, run["mode"])
    fault = FAULTS.get(case)
    if lifecycle:
        evidence = check_lifecycle(text, run["windowEvents"], case == "close-minimized", retirement)
    elif case in REBUILD_CHAIN_CASES:
        evidence = check_rebuild_chain(text, REBUILD_CHAIN_CASES[case], retirement)
    elif case in SHUTDOWN_FAULTS:
        evidence = check_shutdown_fault(text, case)
    elif fault:
        evidence = check_fault(text, case, fault)
    else:
        evidence = check_cancellation(text, *CASES[case][1:], retirement)
    evidence.setdefault("generationReleases", check_releases(text, retirement))
    run.update(evidence)
    if run["mode"] == "api-dump":
        calls = check_api_dump(text, evidence["frames"], fault)
        if lifecycle:
            calls.update(check_lifecycle_api_dump(text, case == "close-minimized"))
        if case in SHUTDOWN_FAULTS:
            operation, _ = SHUTDOWN_FAULTS[case]
            simulated = lines(text, SIMULATION)[0].start()
            destroy = api_calls(text, "vkDestroyDevice")
            require(len(destroy) == 1 and
                    any(simulated < call.position < destroy[0].position and call.result == "VkResult VK_SUCCESS (0)"
                        for call in api_calls(text, operation)), "Missing real fallback drain before destroy")
            calls["fallbackDrain"] = operation
        run["realVulkanCalls"] = calls


def write_manifest(path, report):
    with tempfile.NamedTemporaryFile(mode="w", dir=path.parent, delete=False, encoding="utf-8") as stream:
        json.dump(report, stream, indent=2, ensure_ascii=False)
        stream.write("\n")
    os.replace(stream.name, path)


def expected_exit_code(case):
    if case in FAULTS:
        return FAULTS[case].exit_code
    if case == "rebuild-chain-mailbox":
        return None  # Decided by present fences and the surface's supported modes.
    return int(case in SHUTDOWN_FAULTS)


def run_checks(args):
    args.output.mkdir(parents=True)
    manifest = args.output / "manifest.json"
    modes = ("sync", "api-dump") if args.api_dump else ("sync",)
    executable = args.sandbox.resolve()
    cases = tuple(dict.fromkeys(args.case or CASES))
    report = {"schemaVersion": 1, "suite": "window-checks", "status": "running",
              "build": {"executable": str(executable)},
              "requestedAdapter": str(args.adapter) if args.adapter else "auto",
              "timeoutSeconds": args.timeout,
              "notRun": ["desktop-pixels", "offscreen", *(case for case in CASES if case not in cases)],
              "layerEnvironment": {mode: layer_settings(mode) for mode in modes}, "runs": []}
    adapter = ("--adapter", str(args.adapter)) if args.adapter else ()
    for mode in modes:
        for case in cases:
            report["runs"].append({"case": case, "mode": mode, "status": "not-run", "log": f"{case}.{mode}.log",
                                   "arguments": ["--window", *CASES[case], *adapter],
                                   "expectedSandboxExitCode": expected_exit_code(case)})
    write_manifest(manifest, report)
    report["status"] = "failed"
    try:
        report["build"]["sha256"] = hashlib.sha256(executable.read_bytes()).hexdigest()
        for run in report["runs"]:
            run["status"] = "failed"
            try:
                run_case(args, report, run)
                run["status"] = "passed"
            except subprocess.TimeoutExpired:
                run["sandboxExitCode"] = None
                run["error"] = f"Sandbox timed out after {args.timeout:g} seconds"
                if "windowPhase" in run:
                    run["error"] += f" while waiting for {run['windowPhase']}"
            except (OSError, ValueError) as error:
                run["error"] = str(error)
            message = f"{run['case']} [{run['mode']}]: {run['status']}"
            if "error" in run:
                message += f" ({run['error']})"
            print(message, flush=True)
        if all(run["status"] == "passed" for run in report["runs"]):
            report["status"] = "passed"
    except (OSError, KeyboardInterrupt) as error:
        report["error"] = str(error) or "Interrupted"
        print(f"Window checks failed: {report['error']}", file=sys.stderr)
    finally:
        write_manifest(manifest, report)
    print(manifest)
    return int(report["status"] != "passed")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--output", required=True, type=Path, help="new directory for logs and manifest")
    parser.add_argument("--sandbox", type=Path, default=DEFAULT_SANDBOX)
    parser.add_argument("--adapter", type=uuid.UUID)
    parser.add_argument("--timeout", type=float, default=30, help="per-process deadline in seconds (default: 30)")
    parser.add_argument("--case", action="append", choices=CASES, help="run only this case; may be repeated")
    parser.add_argument("--api-dump", action="store_true", help="repeat the selected cases with the API dump layer")
    args = parser.parse_args()
    if not math.isfinite(args.timeout) or args.timeout <= 0:
        parser.error("--timeout must be finite and positive")
    if os.name != "nt":
        parser.error("window checks require a Windows desktop session")
    try:
        return run_checks(args)
    except OSError as error:
        print(f"Window checks failed: {error}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    sys.exit(main())
