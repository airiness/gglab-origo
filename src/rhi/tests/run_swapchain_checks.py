"""Check the hidden-window RHI cancellation, rebuild and fault scenarios."""

import argparse
import math
from pathlib import Path
import re
import subprocess
import sys
from typing import NamedTuple, Optional
import uuid

ROOT = Path(__file__).resolve().parents[3]
if not __package__:  # Allow direct execution as well as python -m.
    sys.path.insert(0, str(ROOT))

from tools.d3d12_diagnostics import D3D12_DEBUG_ENV, D3D12_PREFIX, D3D12_VALIDATION, d3d12_evidence
from tools.vulkan_layers import check_diagnostics, check_layers, layer_environment
from tools.window_checks import (ACQUIRED, CLEANUP, PRESENTED, SWAPCHAIN,
                                 api_calls, check_api_dump, check_releases, frame_record,
                                 lines, read_acquisitions, read_completed_frames, read_identity,
                                 read_log, read_presentations, read_releases, record_identity,
                                 require, run_suite)

DEFAULT_TEST_PROGRAM = ROOT / "build/windows-vs2026-x64/Develop/origo-rhi-swapchain-tests.exe"
# These scenarios confirm each frame before the next submit, or render just one unconfirmed frame.
MAX_COMMAND_POOLS = 1
NO_ADAPTER = 77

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
    # Execution is unknown, so teardown keeps the device, surface and instance until exit.
    retained: bool = False

    @property
    def exit_code(self):
        return int(self.confirmed < 2)


DEVICE_FAULT_STOP = "Fault test stopped: the device fault blocks further acquire and begin"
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
    "device-lost": Fault("vkQueueSubmit2", "swapchain frame", -4, 1, 1, 1, DEVICE_FAULT_STOP,
                         "vkQueueSubmit2: swapchain frame", -4),
    "execution-unknown": Fault("vkQueueSubmit2", "swapchain frame", -13, 1, 1, 1, DEVICE_FAULT_STOP,
                               "vkQueueSubmit2: swapchain frame", -13, retained=True),
}
CLEANUP_FAULTS = ("cleanup-not-enqueued", "cleanup-exhausted", "cleanup-present-not-enqueued")

SHUTDOWN_FAULTS = {"shutdown-wait-timeout": ("vkWaitSemaphores", 2),
                   "shutdown-device-lost": ("vkDeviceWaitIdle", -4)}

# The collection after the rebuild to generation 2 fails with this result.
REBUILD_FAULTS = {"rebuild-collect-error": -1, "rebuild-device-lost": -4}
NATIVE_REBUILD = "native-rebuild-collect-error"
NATIVE_SHUTDOWN = "native-shutdown-device-lost"
NATIVE_WAIT_FAULTS = {NATIVE_REBUILD: ("vkWaitForFences", -1),
                      NATIVE_SHUTDOWN: ("vkDeviceWaitIdle", -4)}
NATIVE_REBUILD_REQUIRES_FENCES = "Native rebuild collection requires present fences."
NATIVE_WAIT_FAULT = r"Vulkan wait fault: (vk\w+) completed; returning VkResult (-?\d+)"
VK_SUCCESS = "VkResult VK_SUCCESS (0)"
VK_TIMEOUT = "VkResult VK_TIMEOUT (2)"

REBUILD_CHAIN_CASES = {"rebuild-chain-fifo": "fifo", "rebuild-chain-mailbox": "mailbox"}

CANCELLATION_CASES = {f"cancel-{point}-{after}": (point, after)
                      for point in ("acquire", "record") for after in ("continue", "rebuild", "close")}
FOREIGN_OBJECTS = "foreign-objects"
CASES = (*CANCELLATION_CASES, *REBUILD_CHAIN_CASES, FOREIGN_OBJECTS, *FAULTS, *SHUTDOWN_FAULTS,
         *REBUILD_FAULTS, *NATIVE_WAIT_FAULTS)
# The fault cases exercise Vulkan result handling.
DXGI_CASES = (*CANCELLATION_CASES, *REBUILD_CHAIN_CASES, FOREIGN_OBJECTS)
DXGI_RETIREMENT = "DXGI queue tail"

SIMULATION = (r"\[simulation\] (vk\w+): (.+) at timeline (\d+), call (\d+); "
              r"skipped Vulkan call \(VkResult (-?\d+)\)")
RETAINED = r"Retained (?:Vulkan|D3D12) (\w+) until process exit"
INCOMPLETE_REJECTED = "Incomplete submissions rejected; completing the same list and image"
FOREIGN_REJECTED = "Foreign object test: foreign surface, foreign adapter and stale adapter rejected"
REBUILD_COLLECTION = ("vkWaitForFences", "swapchain rebuild collection")
REBUILD_RECOVERED = "Rebuild collection test: generation 2 stayed usable after the failed collection"
REBUILD_CHAIN = "Rebuild chain test: generations 1 and 2 presented once before rebuilding to generation 3"
MAILBOX_NEEDS_PRESENT_FENCES = ("create swapchain: MAILBOX needs present fences to release old "
                               "generations, and this device has none")
MAILBOX_SURFACE_UNSUPPORTED = "create swapchain: the surface does not support MAILBOX"
DXGI_MAILBOX_REJECTED = "DXGI rejected MAILBOX"
DXGI_REACQUIRED = "DXGI cancellation: same back buffer reacquired without Present"
CANCELLATION_PASSED = r"Window cancellation test passed: (\d+) cleanup submissions"
RECORD_RETURN = "Cancel test after record: returning the image with the recorded list"
ACQUIRE_RETURN = "Cancel test after acquire: no command list recorded"

def check_cancellation(text, point, after, retirement):
    presentations = read_completed_frames(text)
    generations = lines(text, SWAPCHAIN)
    require(generations and int(generations[0][1]) == 1 and int(generations[0][5]) > 0,
            "Missing initial swapchain geometry")
    expected = 2 * int(generations[0][5]) + 2 if after == "continue" else 1
    passed = lines(text, CANCELLATION_PASSED)
    require(len(passed) == 1 and int(passed[0][1]) == expected, "Unexpected cancellation test result")
    batches = [event[3] for event in presentations]
    require(batches.count("cleanup") == expected and batches[:expected] == ["cleanup"] * expected,
            "Cleanup did not run before the clear sequence or had an unexpected count")

    recorded = lines(text, re.escape(RECORD_RETURN))
    acquire_only = lines(text, re.escape(ACQUIRE_RETURN))
    returns, other = (recorded, acquire_only) if point == "record" else (acquire_only, recorded)
    require(len(returns) == expected and not other, "The cancellation did not take the requested return path")
    acquires = lines(text, ACQUIRED)
    for acquire, announced, event in zip(acquires, returns, presentations):
        require(acquire.start() < announced.start() < event[0],
                "An image return was not announced between its acquire and its cleanup present")
    # The first recorded return reuses the list that was rejected empty and then unfinished.
    repaired = lines(text, re.escape(INCOMPLETE_REJECTED))
    require(len(repaired) == (point == "record") and
            all(acquires[0].start() < match.start() < returns[0].start() for match in repaired),
            "The rejected list and image were not completed before the first return")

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


def read_frames_after(text, start):
    """Frames acquired after start. Each is presented before the next acquire, from timeline 1."""
    acquires = [match for match in lines(text, ACQUIRED) if match.start() > start]
    frames = [event for event in read_presentations(text) if event[0] > start]
    require([event[1] for event in frames] == [tuple(map(int, match.groups())) for match in acquires],
            "Each follow-up acquire must have one matching present in acquire order")
    require([event[2] for event in frames] == list(range(1, len(frames) + 1)),
            "The first follow-up frame did not take timeline 1, or the timeline skipped a value")
    for acquire, event, following in zip(acquires, frames, [*acquires[1:], None]):
        require(acquire.start() < event[0] and (following is None or event[0] < following.start()),
                "Image was not presented between its acquire and the next acquire")
    return frames


def check_dxgi_cancellation(text, point, after):
    """DXGI releases a cancelled image without a submission, so Acquire returns the same buffer."""
    generations = lines(text, SWAPCHAIN)
    require(generations and int(generations[0][1]) == 1 and int(generations[0][5]) > 0,
            "Missing initial swapchain geometry")
    expected = 2 * int(generations[0][5]) + 2 if after == "continue" else 1
    passed = lines(text, CANCELLATION_PASSED)
    require(len(passed) == 1 and int(passed[0][1]) == 0, "DXGI cancellation reported cleanup submissions")
    end = passed[0].start()
    require(not lines(text, CLEANUP) and not [event for event in read_presentations(text) if event[0] < end],
            "DXGI cancellation submitted or presented an image")

    cancelled = [match for match in lines(text, ACQUIRED) if match.start() < end]
    recorded = lines(text, re.escape(RECORD_RETURN))
    acquire_only = lines(text, re.escape(ACQUIRE_RETURN))
    returns, other = (recorded, acquire_only) if point == "record" else (acquire_only, recorded)
    require(len(cancelled) == len(returns) == expected and not other,
            "The cancellation did not take the requested release path")
    require({(match[2], match[3]) for match in cancelled} == {("1", cancelled[0][3])},
            "DXGI advanced the back buffer or the generation after a cancellation")
    for acquire, announced, following in zip(cancelled, returns, [*cancelled[1:], None]):
        require(acquire.start() < announced.start() and (following is None or announced.start() < following.start()),
                "A release was not announced between its acquire and the next acquire")
    reacquired = lines(text, re.escape(DXGI_REACQUIRED))
    require(len(reacquired) == 1 and returns[-1].start() < reacquired[0].start() < end,
            "The cancelled back buffer was not reacquired before the follow-up")
    # The first recorded release follows the list that was rejected empty and then unfinished.
    repaired = lines(text, re.escape(INCOMPLETE_REJECTED))
    require(len(repaired) == (point == "record") and
            all(cancelled[0].start() < match.start() < returns[0].start() for match in repaired),
            "The rejected list and image were not completed before the first release")

    frames = read_frames_after(text, end)
    if after == "close":
        require(len(generations) == 1 and not frames, "Close test drew or rebuilt after the release")
    else:
        colors = [event[3] for event in frames]
        require(colors and colors[0] == "red" and "cyan" in colors and "red" not in colors[colors.index("cyan"):],
                "The red then cyan sequence did not run after the release")
        generation = 2 if after == "rebuild" else 1
        require(len(generations) == generation and generations[-1].start() < end and
                (generation == 1 or reacquired[0].start() < generations[-1].start()) and
                all(event[1][1] == generation for event in frames),
                "The follow-up did not draw on the expected generation")
    return {"frames": [frame_record(image, value, batch) for _, image, value, batch in frames],
            "cleanupCount": 0, "releasedAcquisitions": expected, "reacquiredImageIndex": int(cancelled[0][3]),
            "generationReleases": check_releases(text, DXGI_RETIREMENT, old_in_run=after == "rebuild")}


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


def read_native_wait_fault(text, case):
    operation, code = NATIVE_WAIT_FAULTS[case]
    marked = lines(text, NATIVE_WAIT_FAULT)
    require([match.groups() for match in marked] == [(operation, str(code))] and not lines(text, SIMULATION),
            "Expected one error after completing the real Vulkan wait")
    return marked[0]


def check_shutdown_fault(text, case):
    events = read_completed_frames(text)
    colors = [event[3] for event in events]
    require(colors and colors[0] == "red" and colors[-1] == "cyan" and
            "red" not in colors[colors.index("cyan"):], "Shutdown fault requires the normal red then cyan frames")
    native = case == NATIVE_SHUTDOWN
    operation, code = (NATIVE_WAIT_FAULTS if native else SHUTDOWN_FAULTS)[case]
    last = events[-1][2]
    if native:
        fault = read_native_wait_fault(text, case)
    else:
        simulation = lines(text, SIMULATION)
        require([match.groups() for match in simulation] == [(operation, "swapchain shutdown", str(last), "1", str(code))],
                "Expected the fault only during the swapchain's final drain")
        fault = simulation[0]
    require(events[-1][0] < fault.start(), "Expected the fault only during the swapchain's final drain")
    message = {"vkWaitSemaphores": "graphics timeline", "vkDeviceWaitIdle": "device idle"}[operation]
    error = lines(text, rf"{operation}: swapchain shutdown: {message}; last submitted timeline {last}, "
                        rf"last confirmed timeline (\d+); no unreturned image \(VkResult {code}\)")
    require(len(error) == 1 and error[0].start() > fault.start(), "Missing final drain failure diagnostic")
    confirmed = int(error[0][1])
    # A timed-out wait confirms nothing new; a device-idle failure follows a successful timeline wait.
    require(confirmed < last if operation == "vkWaitSemaphores" else confirmed == last,
            "The final drain reported an unexpected confirmed point")
    evidence = {"frames": [frame_record(image, value, batch) for _, image, value, batch in events],
                "shutdownDiagnostic": error[0][0], "lastSubmittedTimelineValue": last,
                "confirmedTimelineValue": confirmed}
    if native:
        evidence["nativeWaitFault"] = {"operation": operation, "returnedVkResult": code}
    else:
        evidence["simulations"] = [simulation_record(fault)]
    return evidence


def expected_mailbox_rejection(text, retirement):
    if retirement == DXGI_RETIREMENT:
        return DXGI_MAILBOX_REJECTED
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
    dxgi = retirement == DXGI_RETIREMENT
    extents = [(int(record[2]), int(record[3])) for record in records]
    require(not dxgi or all(before != after for before, after in zip(extents, extents[1:])),
            "The DXGI chain did not resize the back buffers for each generation")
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
    elif dxgi:
        # The queue tail retires each generation inside its own rebuild.
        require(all(released[generation][2] == DXGI_RETIREMENT and
                    released[generation].start() < records[generation].start() for generation in (1, 2)),
                "DXGI did not release generations 1 and 2 before publishing their replacements")
    else:
        require(all(released[generation][2] == "present fences" for generation in (1, 2)),
                "Generations 1 and 2 were not released by their present fences")
    return {"mailboxRejected": False,
            "frames": [frame_record(image, value, batch) for _, image, value, batch in frames],
            "generationReleases": check_releases(text, retirement, old_in_run=True)}


def check_foreign_objects(text):
    records = lines(text, SWAPCHAIN)
    rejected = lines(text, re.escape(FOREIGN_REJECTED))
    require(len(rejected) == 1 and len(records) == 1 and rejected[0].start() < records[0].start(),
            "Foreign objects were not all rejected before the swapchain was created")
    frames = read_completed_frames(text)
    colors = [event[3] for event in frames]
    require(colors and colors[0] == "red" and colors[-1] == "cyan" and "red" not in colors[1:],
            "The red then cyan frames did not follow the rejections")
    return {"frames": [frame_record(image, value, batch) for _, image, value, batch in frames]}


def check_rebuild_fault(text, case, retirement):
    native = case == NATIVE_REBUILD
    if native:
        operation, code = NATIVE_WAIT_FAULTS[case]
        context = "retired swapchain presents"
        fault = read_native_wait_fault(text, case)
    else:
        code = REBUILD_FAULTS[case]
        operation, context = REBUILD_COLLECTION
        simulation = lines(text, SIMULATION)
        require([match.groups() for match in simulation] == [(operation, context, "1", "1", str(code))],
                "Expected one simulated collection failure after the first frame")
        fault = simulation[0]
    records = lines(text, SWAPCHAIN)
    require([int(record[1]) for record in records] == [1, 2], "The rebuild did not create generation 2")
    frames = read_completed_frames(text)
    error = lines(text, rf"{operation}: {context} \(VkResult {code}\)")
    require(frames and frames[0][3] == "red" and frames[0][1][1] == 1 and len(error) == 1 and
            frames[0][0] < fault.start() < error[0].start() < records[1].start(),
            "The rebuild did not report the failed collection after the first frame")
    after = [event for event in frames if event[0] > records[1].start()]
    evidence = {"frames": [frame_record(image, value, batch) for _, image, value, batch in frames]}
    if native:
        evidence["nativeWaitFault"] = {"operation": operation, "returnedVkResult": code}
    else:
        evidence["simulations"] = [simulation_record(fault)]
    if code == -4:
        stop = lines(text, re.escape(DEVICE_FAULT_STOP))
        require(len(stop) == 1 and not after and records[1].start() < stop[0].start(),
                "Device loss in the rebuild did not block further acquire and begin")
        diagnostic = lines(text, rf"{operation}: {context}; last submitted timeline 1, last confirmed timeline 1; "
                                 rf"no unreturned image \(VkResult {code}\)")
        require(len(diagnostic) == 1 and stop[0].start() < diagnostic[0].start(),
                "Swapchain shutdown did not report the latched device loss")
        evidence["shutdownDiagnostic"] = diagnostic[0][0]
        return evidence
    recovered = lines(text, re.escape(REBUILD_RECOVERED))
    colors = [event[3] for event in after]
    require(len(recovered) == 1 and colors and colors[0] == "red" and colors[-1] == "cyan" and
            all(event[1][1] == 2 for event in after) and after[-1][0] < recovered[0].start(),
            "Generation 2 did not present red then cyan after the failed collection")
    evidence["generationReleases"] = check_releases(text, retirement, old_in_run=True, before=recovered[0].start())
    return evidence

def check_fault_api_dump(text, fault):
    acquire_calls = api_calls(text, "vkAcquireNextImageKHR")
    submits = api_calls(text, "vkQueueSubmit2")
    presents = api_calls(text, "vkQueuePresentKHR")
    waits = api_calls(text, "vkWaitSemaphores")
    waited = [int(call.field("pValues[0]")) for call in waits]
    require(len(acquire_calls) == 2, "Unexpected real acquires in the fault test")
    end = lines(text, re.escape(fault.stop) if fault.stop else "Window fault test recovered")[0].start()
    during = [value for call, value in zip(waits, waited) if call.position < end]
    after = [value for call, value in zip(waits, waited) if call.position > end]
    # Shutdown always waits for the last submitted point, even when it is already confirmed. After an
    # unknown execution no wait can confirm it, so shutdown waits for nothing and keeps the objects.
    require(during == list(range(1, fault.confirmed + 1)) and bool(after) != fault.retained and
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

def expected_exit_code(case):
    if case in FAULTS:
        return FAULTS[case].exit_code
    if case == "rebuild-chain-mailbox":
        return None  # Decided by present fences and the surface's supported modes.
    if case in REBUILD_FAULTS:
        return int(REBUILD_FAULTS[case] == -4)
    return int(case in SHUTDOWN_FAULTS or case == NATIVE_SHUTDOWN)


def is_retained(case):
    return case in FAULTS and FAULTS[case].retained


def check_case(text, case, exit_code, retirement):
    dxgi = retirement == DXGI_RETIREMENT
    require(not dxgi or case in DXGI_CASES, f"{case} requires the Vulkan backend")
    # The DXGI test program reports its MAILBOX rejection as a pass.
    expected = 0 if dxgi else expected_exit_code(case)
    if expected is None:
        expected = int(expected_mailbox_rejection(text, retirement) is not None)
    require(exit_code == expected, f"Expected test exit {expected}, got {exit_code}")

    if case in CANCELLATION_CASES and dxgi:
        evidence = check_dxgi_cancellation(text, *CANCELLATION_CASES[case])
    elif case in CANCELLATION_CASES:
        evidence = check_cancellation(text, *CANCELLATION_CASES[case], retirement)
    elif case in REBUILD_CHAIN_CASES:
        evidence = check_rebuild_chain(text, REBUILD_CHAIN_CASES[case], retirement)
    elif case == FOREIGN_OBJECTS:
        evidence = check_foreign_objects(text)
    elif case in SHUTDOWN_FAULTS or case == NATIVE_SHUTDOWN:
        evidence = check_shutdown_fault(text, case)
    elif case in REBUILD_FAULTS or case == NATIVE_REBUILD:
        evidence = check_rebuild_fault(text, case, retirement)
    else:
        evidence = check_fault(text, case, FAULTS[case])
    retained = sorted(match[1] for match in lines(text, RETAINED))
    require(retained == (["device", "instance", "surface"] if is_retained(case) else []),
            f"Teardown retained {retained or 'no'} native objects until exit")
    evidence["retainedUntilExit"] = retained
    if is_retained(case):
        require(not read_releases(text), "A swapchain generation was released although teardown kept the device")
        evidence["generationReleases"] = []
    elif "generationReleases" not in evidence:
        evidence["generationReleases"] = check_releases(text, retirement)
    return evidence


def check_native_shutdown_api_dump(text, fault):
    idle = api_calls(text, "vkDeviceWaitIdle")
    waits = api_calls(text, "vkWaitSemaphores")
    presents = api_calls(text, "vkQueuePresentKHR")
    swapchains = api_calls(text, "vkDestroySwapchainKHR")
    devices = api_calls(text, "vkDestroyDevice")
    require(len(idle) == 2 and all(call.result == VK_SUCCESS for call in idle) and
            presents and any(presents[-1].position < wait.position < idle[0].position and
                             wait.field("pValues[0]") == str(len(presents)) for wait in waits) and
            len(swapchains) == len(devices) == 1 and
            idle[0].position < fault < idle[1].position < swapchains[0].position < devices[0].position,
            "Expected final timeline wait, real idle, injected result, successful fallback idle and destruction in order")
    return {"fallbackDrain": "vkDeviceWaitIdle"}


def check_native_rebuild_api_dump(text, fault):
    presents = api_calls(text, "vkQueuePresentKHR")
    created = api_calls(text, "vkCreateSwapchainKHR")
    require(len(presents) >= 3 and len(created) == 2 and all(call.result == VK_SUCCESS for call in created),
            "Expected one presented predecessor and its replacement")
    predecessor = presents[0].field("pSwapchains[0]")
    fence = presents[0].field("pFences[0]")
    require(created[0].position < presents[0].position < created[1].position < fault and
            created[1].field("oldSwapchain") == predecessor and
            all(call.field("pSwapchains[0]") != predecessor for call in presents[1:]),
            "The failure did not follow replacement of the presented native swapchain")
    waits = [call for call in api_calls(text, "vkWaitForFences") if call.fields("pFences[0]") == [fence]]
    initial = [call for call in waits if created[1].position < call.position < fault]
    require(initial and initial[0].field("timeout") == "0" and initial[0].result in (VK_SUCCESS, VK_TIMEOUT)
            and initial[-1].result == VK_SUCCESS, "The retired present fence was not settled before the override")
    destroyed = [call for call in api_calls(text, "vkDestroySwapchainKHR")
                 if call.field("swapchain") == predecessor]
    require(len(destroyed) == 1 and fault < destroyed[0].position < presents[-1].position and
            any(fault < call.position < destroyed[0].position and call.result == VK_SUCCESS and
                call.field("timeout") == "0" for call in waits),
            "The predecessor was not kept until a later successful poll of its present fence")
    return {"retiredSwapchain": predecessor, "retiredPresentFence": fence}


def check_case_api_dump(text, case, frames):
    calls = check_api_dump(text, frames, max_command_pools=MAX_COMMAND_POOLS)
    if case in FAULTS:
        check_fault_api_dump(text, FAULTS[case])
    if is_retained(case):
        destroyed = [name for name in ("vkDestroySwapchainKHR", "vkDestroyDevice", "vkDestroySurfaceKHR",
                                       "vkDestroyInstance") if api_calls(text, name)]
        require(not destroyed, f"Teardown destroyed retained objects: {', '.join(destroyed)}")
    if case in SHUTDOWN_FAULTS:
        operation, _ = SHUTDOWN_FAULTS[case]
        simulated = lines(text, SIMULATION)[0].start()
        destroy = api_calls(text, "vkDestroyDevice")
        require(len(destroy) == 1 and
                any(simulated < call.position < destroy[0].position and call.result == "VkResult VK_SUCCESS (0)"
                    for call in api_calls(text, operation)), "Missing real fallback drain before destroy")
        calls["fallbackDrain"] = operation
    elif case in NATIVE_WAIT_FAULTS:
        marker = read_native_wait_fault(text, case).start()
        check = check_native_rebuild_api_dump if case == NATIVE_REBUILD else check_native_shutdown_api_dump
        calls.update(check(text, marker))
    return calls


def scenario_arguments(case, args):
    backend = ["--backend", "d3d12"] if args.backend == "d3d12" else []
    adapter = ["--adapter", str(args.adapter)] if args.adapter else []
    return [case, *backend, *adapter]


def check_d3d12_validation(text, case):
    """Strict D3D12 runs allow no warnings. The foreign-object test creates a second Instance."""
    evidence = d3d12_evidence(text, instances=2 if case == FOREIGN_OBJECTS else 1, allowed_warnings=())
    require(evidence["status"] == "passed", evidence.get("error"))
    return evidence


def run_case(args, report, run):
    env = layer_environment(report["layerEnvironment"][run["mode"]])
    log_path = args.output / run["log"]
    command = [report["build"]["executable"], *run["arguments"]]
    with log_path.open("xb") as log:
        result = subprocess.run(command, env=env, stdout=log, stderr=subprocess.STDOUT, timeout=args.timeout)
    run["testExitCode"] = result.returncode
    text = read_log(log_path)
    configuration, device, retirement = read_identity(text, args.backend)
    record_identity(args, report, run, configuration, device, retirement)
    case = run["case"]
    if run["expectedTestExitCode"] is None:
        run["expectedTestExitCode"] = int(expected_mailbox_rejection(text, retirement) is not None)
    if args.backend == "d3d12":
        run["validation"] = check_d3d12_validation(text, case)
    else:
        run["observedDeviceLayers"] = check_layers(text, run["mode"])
    evidence = check_case(text, case, result.returncode, retirement)
    run.update(evidence)
    if run["mode"] == "api-dump":
        run["realVulkanCalls"] = check_case_api_dump(text, case, evidence["frames"])


def list_cases(program, timeout):
    """The case names registered by this build of the test program."""
    result = subprocess.run([str(program.resolve()), "--list-cases"], stdout=subprocess.PIPE,
                            stderr=subprocess.STDOUT, timeout=timeout)
    names = result.stdout.decode("utf-8", errors="replace").split()
    unknown = [name for name in names if name not in CASES]
    require(result.returncode == 0 and names and not unknown,
            f"The test program's case list does not match this runner: {' '.join(unknown) or 'no cases'}")
    return names


def run_checks(args):
    d3d12 = args.backend == "d3d12"
    offered = DXGI_CASES if d3d12 else CASES
    available = [case for case in list_cases(args.test_program, args.timeout) if case in offered]
    unavailable = [case for case in args.case or () if case not in available]
    require(not unavailable, f"This build of the test program does not offer {', '.join(unavailable)}")
    # Native wait cases are explicit in the strict runner. The rebuild case needs present fences.
    args.case = args.case or [case for case in available if case not in NATIVE_WAIT_FAULTS]
    cases = {case: {"arguments": scenario_arguments(case, args),
                    "expectedTestExitCode": 0 if d3d12 else expected_exit_code(case)} for case in offered}
    layer_environments = {D3D12_VALIDATION: {D3D12_DEBUG_ENV: "1"}} if d3d12 else None
    return run_suite(args, args.test_program, "rhi-swapchain-checks", cases, run_case, "testExitCode",
                     layer_environments=layer_environments)


def run_ctest_case(args):
    d3d12 = args.backend == "d3d12"
    # A build without the deployed Debug Layer still checks the D3D12 logs.
    env = layer_environment({D3D12_DEBUG_ENV: "0" if args.no_debug_layer else "1"}) if d3d12 else None
    # Terminal scenarios deliberately exit with an error. Check the associated evidence too.
    command = [str(args.test_program.resolve()), *scenario_arguments(args.ctest_case, args)]
    result = subprocess.run(command, env=env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                            timeout=args.timeout)
    text = result.stdout.decode("utf-8", errors="replace").replace("\r\n", "\n")
    print(text, end="")
    if not d3d12:
        check_diagnostics(text)
    no_adapter = lines(text, r"No eligible presentation adapter\.")
    if result.returncode == NO_ADAPTER and not args.adapter and no_adapter:
        require(len(no_adapter) == 1, "The test reported more than one adapter skip")
        return NO_ADAPTER
    _, device, retirement = read_identity(text, args.backend)
    identity = f"luid:{device['luid']}" if d3d12 else device["uuid"]
    require(not args.adapter or identity == str(args.adapter), "Test selected a different adapter")
    if result.returncode == NO_ADAPTER:
        require(args.ctest_case == NATIVE_REBUILD and retirement.startswith("base WSI (") and
                len(lines(text, re.escape(NATIVE_REBUILD_REQUIRES_FENCES))) == 1 and
                not lines(text, SWAPCHAIN) and not lines(text, NATIVE_WAIT_FAULT),
                "Unexpected native wait case skip")
        return NO_ADAPTER
    if d3d12 and args.no_debug_layer:
        require(D3D12_PREFIX not in text, "The D3D12 test reported InfoQueues without the Debug Layer")
    elif d3d12:
        check_d3d12_validation(text, args.ctest_case)
    check_case(text, args.ctest_case, result.returncode, retirement)
    return 0


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    mode = parser.add_mutually_exclusive_group(required=True)
    mode.add_argument("--output", type=Path, help="new directory for logs and manifest")
    mode.add_argument("--ctest-case", choices=CASES, help=argparse.SUPPRESS)
    parser.add_argument("--test-program", type=Path, default=DEFAULT_TEST_PROGRAM)
    parser.add_argument("--backend", choices=("vulkan", "d3d12"), default="vulkan",
                        help="D3D12 runs the Debug Layer and requires empty D3D12 and DXGI InfoQueues")
    parser.add_argument("--adapter", help="Vulkan UUID or a D3D12 luid:<16 hex digits>")
    parser.add_argument("--timeout", type=float, default=30, help="per-process deadline in seconds (default: 30)")
    parser.add_argument("--case", action="append", choices=CASES, help="run only this case; may be repeated")
    parser.add_argument("--api-dump", action="store_true", help="repeat the selected cases with the API dump layer")
    # CTest passes this when the build does not deploy the D3D12 Debug Layer.
    parser.add_argument("--no-debug-layer", action="store_true", help=argparse.SUPPRESS)
    args = parser.parse_args()
    if not math.isfinite(args.timeout) or args.timeout <= 0:
        parser.error("--timeout must be finite and positive")
    if args.backend == "d3d12":
        if args.api_dump:
            parser.error("--api-dump requires the Vulkan backend")
        faults = [case for case in args.case or (args.ctest_case,) if case and case not in DXGI_CASES]
        if faults:
            parser.error(f"{', '.join(faults)} requires the Vulkan backend")
        if args.adapter and not re.fullmatch(r"luid:[0-9a-fA-F]{16}", args.adapter):
            parser.error("expected a D3D12 adapter as luid:<16 hex digits>")
        if args.adapter:
            args.adapter = args.adapter.lower()
    elif args.adapter:
        try:
            args.adapter = uuid.UUID(args.adapter)
        except ValueError:
            parser.error("expected a Vulkan adapter UUID")
    if args.no_debug_layer and not (args.ctest_case and args.backend == "d3d12"):
        parser.error("--no-debug-layer applies only to D3D12 CTest cases")
    try:
        return run_ctest_case(args) if args.ctest_case else run_checks(args)
    except (OSError, ValueError, subprocess.TimeoutExpired) as error:
        if isinstance(error, subprocess.TimeoutExpired) and error.stdout:
            print(error.stdout.decode("utf-8", errors="replace"), end="")
        print(f"RHI swapchain checks failed: {error}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    sys.exit(main())
