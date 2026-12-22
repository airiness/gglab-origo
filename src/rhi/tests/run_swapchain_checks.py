"""Check the hidden-window RHI cancellation, rebuild and fault scenarios."""

import argparse
import math
from pathlib import Path
import re
import subprocess
import sys
import uuid

ROOT = Path(__file__).resolve().parents[3]
if not __package__:  # Allow direct execution as well as python -m.
    sys.path.insert(0, str(ROOT))

from tools.d3d12_diagnostics import D3D12_DEBUG_ENV, D3D12_PREFIX, D3D12_VALIDATION, d3d12_evidence
from tools.rhi_diagnostics import check_teardown
from tools.vulkan_layers import check_diagnostics, check_layers, layer_environment
from tools.window_checks import (ACQUIRED, CLEANUP, PRESENTED, SWAPCHAIN, VK_ACCEPTED, VK_SUCCESS,
                                 api_calls, check_api_dump, check_releases, frame_record,
                                 lines, read_completed_frames, read_identity,
                                 read_image, read_log, read_presentations, read_releases,
                                 read_swapchains, record_identity, require, run_suite)

DEFAULT_TEST_PROGRAM = ROOT / "build/windows-vs2026-x64/Develop/origo-rhi-swapchain-tests.exe"
# These scenarios confirm each frame before the next submit, or render just one unconfirmed frame.
MAX_COMMAND_POOLS = 1
NO_ADAPTER = 77

NATIVE_REBUILD = "native-rebuild-collect-error"
NATIVE_SHUTDOWN = "native-shutdown-device-lost"
NATIVE_WAIT_FAULTS = {NATIVE_REBUILD: ("vkWaitForFences", -1),
                      NATIVE_SHUTDOWN: ("vkDeviceWaitIdle", -4)}
NATIVE_REBUILD_REQUIRES_FENCES = "Native rebuild collection requires present fences."
NATIVE_WAIT_FAULT = r"Vulkan wait fault: (vk\w+) completed; returning VkResult (-?\d+)"
VK_TIMEOUT = "VkResult VK_TIMEOUT (2)"

IMMEDIATE = "rebuild-chain-immediate"
MODE_REJECTED = 3
REBUILD_CHAIN_CASES = {"rebuild-chain-fifo": "fifo", "rebuild-chain-mailbox": "mailbox", IMMEDIATE: "immediate"}

CANCELLATION_CASES = {f"cancel-{point}-{after}": (point, after)
                      for point in ("acquire", "record") for after in ("continue", "rebuild", "close")}
FOREIGN_OBJECTS = "foreign-objects"
DXGI_CASES = (*CANCELLATION_CASES, *REBUILD_CHAIN_CASES, FOREIGN_OBJECTS)
CASES = (*DXGI_CASES, *NATIVE_WAIT_FAULTS)
DXGI_RETIREMENT = "DXGI queue tail"

RETAINED = r"Retained (?:Vulkan|D3D12) (\w+) until process exit"
INCOMPLETE_REJECTED = "Incomplete submissions rejected; completing the same list and image"
FOREIGN_REJECTED = "Foreign object test: foreign surface, foreign adapter and stale adapter rejected"
REBUILD_RECOVERED = "Rebuild collection test: generation 2 stayed usable after the failed collection"
REBUILD_CHAIN = "Rebuild chain test: generations 1 and 2 presented once before rebuilding to generation 3"
MAILBOX_NEEDS_PRESENT_FENCES = ("create swapchain: MAILBOX needs present fences to release old "
                               "generations, and this device has none")
MAILBOX_SURFACE_UNSUPPORTED = "create swapchain: the surface does not support MAILBOX"
IMMEDIATE_NEEDS_PRESENT_FENCES = ("create swapchain: IMMEDIATE needs present fences to release old "
                                  "generations, and this device has none")
IMMEDIATE_SURFACE_UNSUPPORTED = "create swapchain: the surface does not support IMMEDIATE"
SURFACE_PROBE = r"Vulkan surface IMMEDIATE: (.+)"
CREATE_PROBE = r"Vulkan swapchain create: (.+)"
DXGI_MAILBOX_REJECTED = "DXGI rejected MAILBOX"
DXGI_NO_TEARING = "create swapchain: DXGI does not support tearing for IMMEDIATE"
DXGI_QUERY = "DXGI CheckFeatureSupport: PRESENT_ALLOW_TEARING "
DXGI_CALL = r"DXGI (?:CheckFeatureSupport|CreateSwapChainForHwnd|ResizeBuffers|Present): .*"
# DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING and DXGI_PRESENT_ALLOW_TEARING are different SDK flags.
DXGI_CHAIN_TEARING = 0x800
DXGI_PRESENT_TEARING = 0x200
DXGI_REACQUIRED = "DXGI cancellation: same back buffer reacquired without Present"
CANCELLATION_PASSED = r"Window cancellation test passed: (\d+) cleanup submissions"
RECORD_RETURN = "Cancel test after record: returning the image with the recorded list"
ACQUIRE_RETURN = "Cancel test after acquire: no command list recorded"

def check_cancellation(text, point, after, retirement):
    presentations = read_completed_frames(text)
    generations = read_swapchains(text, "FIFO")
    require(int(generations[0]["generation"]) == 1 and int(generations[0]["image_count"]) > 0,
            "Missing initial swapchain geometry")
    expected = 2 * int(generations[0]["image_count"]) + 2 if after == "continue" else 1
    passed = lines(text, CANCELLATION_PASSED)
    require(len(passed) == 1 and int(passed[0][1]) == expected, "Unexpected cancellation test result")
    batches = [event.batch for event in presentations]
    require(batches.count("cleanup") == expected and batches[:expected] == ["cleanup"] * expected,
            "Cleanup did not run before the clear sequence or had an unexpected count")

    recorded = lines(text, re.escape(RECORD_RETURN))
    acquire_only = lines(text, re.escape(ACQUIRE_RETURN))
    returns, other = (recorded, acquire_only) if point == "record" else (acquire_only, recorded)
    require(len(returns) == expected and not other, "The cancellation did not take the requested return path")
    acquires = lines(text, ACQUIRED)
    for acquire, announced, event in zip(acquires, returns, presentations):
        require(acquire.start() < announced.start() < event.position,
                "An image return was not announced between its acquire and its cleanup present")
    # The first recorded return reuses the list that was rejected empty and then unfinished.
    repaired = lines(text, re.escape(INCOMPLETE_REJECTED))
    require(len(repaired) == (point == "record") and
            all(acquires[0].start() < match.start() < returns[0].start() for match in repaired),
            "The rejected list and image were not completed before the first return")

    require(presentations[expected - 1][0] < passed[0].start() and
            (len(presentations) == expected or passed[0].start() < presentations[expected].position),
            "Cancellation test did not complete before the follow-up")
    if after == "close":
        require(len(generations) == 1 and len(presentations) == expected,
                "Close test drew or rebuilt after cleanup")
    else:
        colors = batches[expected:]
        require(colors and colors[0] == "red" and "cyan" in colors and "red" not in colors[colors.index("cyan"):],
                "The red then cyan sequence did not run after cleanup")
        if after == "rebuild":
            require(len(generations) > 1 and int(generations[1]["generation"]) == 2 and
                    presentations[0].position < generations[1].start() < presentations[expected].position and
                    presentations[0].image.generation == 1 and presentations[expected].image.generation == 2,
                    "Replacement did not follow cleanup on the previous generation")
    return {"frames": [frame_record(image, value, batch) for _, image, value, batch in presentations],
            "cleanupCount": expected,
            "generationReleases": check_releases(text, retirement, old_in_run=after == "rebuild")}


def read_frames_after(text, start):
    """Frames acquired after start. Each is presented before the next acquire, from timeline 1."""
    acquires = [match for match in lines(text, ACQUIRED) if match.start() > start]
    frames = [event for event in read_presentations(text) if event.position > start]
    require([event.image for event in frames] == [read_image(match) for match in acquires],
            "Each follow-up acquire must have one matching present in acquire order")
    require([event.timeline_value for event in frames] == list(range(1, len(frames) + 1)),
            "The first follow-up frame did not take timeline 1, or the timeline skipped a value")
    for acquire, event, following in zip(acquires, frames, [*acquires[1:], None]):
        require(acquire.start() < event.position and (following is None or event.position < following.start()),
                "Image was not presented between its acquire and the next acquire")
    return frames


def check_dxgi_cancellation(text, point, after):
    """DXGI releases a cancelled image without a submission, so Acquire returns the same buffer."""
    generations = read_swapchains(text, "FIFO")
    require(int(generations[0]["generation"]) == 1 and int(generations[0]["image_count"]) > 0,
            "Missing initial swapchain geometry")
    expected = 2 * int(generations[0]["image_count"]) + 2 if after == "continue" else 1
    passed = lines(text, CANCELLATION_PASSED)
    require(len(passed) == 1 and int(passed[0][1]) == 0, "DXGI cancellation reported cleanup submissions")
    end = passed[0].start()
    require(not lines(text, CLEANUP) and not [event for event in read_presentations(text) if event.position < end],
            "DXGI cancellation submitted or presented an image")

    cancelled = [match for match in lines(text, ACQUIRED) if match.start() < end]
    recorded = lines(text, re.escape(RECORD_RETURN))
    acquire_only = lines(text, re.escape(ACQUIRE_RETURN))
    returns, other = (recorded, acquire_only) if point == "record" else (acquire_only, recorded)
    require(len(cancelled) == len(returns) == expected and not other,
            "The cancellation did not take the requested release path")
    require({(match["generation"], match["index"]) for match in cancelled} == {("1", cancelled[0]["index"])},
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
        colors = [event.batch for event in frames]
        require(colors and colors[0] == "red" and "cyan" in colors and "red" not in colors[colors.index("cyan"):],
                "The red then cyan sequence did not run after the release")
        generation = 2 if after == "rebuild" else 1
        require(len(generations) == generation and generations[-1].start() < end and
                (generation == 1 or reacquired[0].start() < generations[-1].start()) and
                all(event.image.generation == generation for event in frames),
                "The follow-up did not draw on the expected generation")
    return {"frames": [frame_record(image, value, batch) for _, image, value, batch in frames],
            "cleanupCount": 0, "releasedAcquisitions": expected, "reacquiredImageIndex": int(cancelled[0]["index"]),
            "generationReleases": check_releases(text, DXGI_RETIREMENT, old_in_run=after == "rebuild")}


def read_native_wait_fault(text, case):
    operation, code = NATIVE_WAIT_FAULTS[case]
    marked = lines(text, NATIVE_WAIT_FAULT)
    require([match.groups() for match in marked] == [(operation, str(code))],
            "Expected one error after completing the real Vulkan wait")
    return marked[0]


def check_shutdown_fault(text):
    read_swapchains(text, "FIFO")
    events = read_completed_frames(text)
    colors = [event.batch for event in events]
    require(colors and colors[0] == "red" and colors[-1] == "cyan" and
            "red" not in colors[colors.index("cyan"):], "Shutdown fault requires the normal red then cyan frames")
    operation, code = NATIVE_WAIT_FAULTS[NATIVE_SHUTDOWN]
    last = events[-1].timeline_value
    fault = read_native_wait_fault(text, NATIVE_SHUTDOWN)
    require(events[-1][0] < fault.start(), "Expected the fault only during the swapchain's final drain")
    error = lines(text, rf"{operation}: swapchain shutdown: device idle; last submitted timeline {last}, "
                        rf"last confirmed timeline (\d+); no unreturned image \(VkResult {code}\)")
    require(len(error) == 1 and error[0].start() > fault.start(), "Missing final drain failure diagnostic")
    confirmed = int(error[0][1])
    require(confirmed == last, "The final drain reported an unexpected confirmed point")
    return {"frames": [frame_record(image, value, batch) for _, image, value, batch in events],
            "shutdownDiagnostic": error[0][0], "lastSubmittedTimelineValue": last,
            "confirmedTimelineValue": confirmed,
            "nativeWaitFault": {"operation": operation, "returnedVkResult": code}}


def expected_mailbox_rejection(text, retirement):
    if retirement == DXGI_RETIREMENT:
        return DXGI_MAILBOX_REJECTED
    if retirement.startswith("base WSI ("):
        return MAILBOX_NEEDS_PRESENT_FENCES
    if lines(text, re.escape(MAILBOX_SURFACE_UNSUPPORTED)):
        return MAILBOX_SURFACE_UNSUPPORTED
    return None


def expected_immediate_rejection(text, retirement):
    if retirement == DXGI_RETIREMENT:
        return DXGI_NO_TEARING if lines(text, re.escape(DXGI_QUERY + "no")) else None
    if retirement.startswith("base WSI ("):
        return IMMEDIATE_NEEDS_PRESENT_FENCES
    probes = lines(text, SURFACE_PROBE)
    if probes and probes[0][1] == "no":
        return IMMEDIATE_SURFACE_UNSUPPORTED
    return None


def check_dxgi_rebuild(text, mode):
    calls = lines(text, DXGI_CALL)
    errors = lines(text, r"(?:create swapchain|rebuild swapchain|device shutdown|swapchain shutdown|"
                         r"(?:IDXGI|ID3D12)\w+::\w+): .+")
    require(not re.search(r"^(?:device lost|device teardown:|swapchain teardown:)|\(HRESULT 0x[89A-F]",
                          text, re.MULTILINE | re.IGNORECASE), "DXGI device or teardown failure")
    immediate = mode == "immediate"
    if immediate and expected_immediate_rejection(text, DXGI_RETIREMENT):
        require([call[0] for call in calls] == [DXGI_QUERY + "no"] and
                [error[0] for error in errors] == [DXGI_NO_TEARING] and calls[0].start() < errors[0].start() and
                not re.search(r"^(?:Swapchain generation|Acquired window image|Presented |Present out of date|"
                              r"Released swapchain generation|cleanup:|Rebuild chain test:|DXGI Present status:)",
                              text, re.MULTILINE),
                "IMMEDIATE rejection requires a negative tearing query and no window work")
        return {"immediateRejected": True, "reason": DXGI_NO_TEARING, "frames": [],
                "dxgiCalls": [calls[0][0]]}

    evidence = check_rebuild_chain(text, mode, DXGI_RETIREMENT)
    require(not errors, "DXGI rebuild reported a native or swapchain error")
    if mode == "mailbox":
        require(not calls and not read_presentations(text), "MAILBOX reached DXGI instead of failing before the query")
        return evidence

    records = lines(text, SWAPCHAIN)
    frames = evidence["frames"]
    require(len(records) == 3 and all(m["format"] == "RGBA8_UNORM" and m["image_count"] == "2" for m in records),
            "Expected three two-buffer DXGI generations")
    require(len(calls) == int(immediate) + len(records) + len(frames), "Unexpected DXGI call count")
    # Match the forwarded calls to their RHI events, not just to the requested mode.
    chain_flags = DXGI_CHAIN_TEARING if immediate else 0
    interval, flags = (0, DXGI_PRESENT_TEARING) if immediate else (1, 0)
    native = iter(calls)
    start = 0
    if immediate:
        query = next(native)
        require(query[0] == DXGI_QUERY + "yes", "IMMEDIATE requires a successful DXGI tearing query")
        start = query.end()
    releases = read_releases(text)
    images = lines(text, ACQUIRED)
    reports = lines(text, PRESENTED)
    require(len(reports) == len(frames), "DXGI did not present every acquired image")
    index = 0
    for generation, record in enumerate(records, 1):
        name = "CreateSwapChainForHwnd" if generation == 1 else "ResizeBuffers"
        call = next(native)
        expected = f"DXGI {name}: {record['width']}x{record['height']}, flags {chain_flags}"
        require(start <= call.start() < record.start() and call[0] == expected,
                f"Generation {generation} did not use {expected} after retiring its predecessor")
        start = record.end()
        while index < len(frames) and frames[index]["generation"] == generation:
            call = next(native)
            require(start <= images[index].start() < call.start() < reports[index].start() and
                    call[0] == f"DXGI Present: interval {interval}, flags {flags}",
                    f"Wrong DXGI Present call for acquisition {frames[index]['acquisition']}")
            start = reports[index].end()
            index += 1
        require(start <= releases[generation].start(), "DXGI released a generation before its last present")
        start = releases[generation].end()
    require(index == len(frames), "DXGI presented an image from the wrong generation")
    evidence["dxgiCalls"] = [call[0] for call in calls]
    return evidence


def check_immediate(text, retirement):
    probes = lines(text, SURFACE_PROBE)
    creates = lines(text, CREATE_PROBE)
    rejection = expected_immediate_rejection(text, retirement)
    errors = lines(text, r"(?:create swapchain|rebuild swapchain|device shutdown|swapchain shutdown|vk\w+): .+")
    if rejection:
        expected = [] if rejection == IMMEDIATE_NEEDS_PRESENT_FENCES else ["no"]
        require([probe[1] for probe in probes] == expected and [e[0] for e in errors] == [rejection] and
                (not probes or probes[0].start() < errors[0].start()) and not creates and
                not re.search(r"^(?:Swapchain generation|Acquired window image|Presented |Present out of date|"
                              r"Released swapchain generation|cleanup:|Rebuild chain test:|device lost|"
                              r"device teardown:|swapchain teardown:)", text, re.MULTILINE | re.IGNORECASE),
                "IMMEDIATE rejection did not match the capability check or included window work")
        return {"immediateRejected": True, "reason": rejection, "frames": []}

    records = lines(text, SWAPCHAIN)
    require(not errors and retirement.endswith(" present fences") and len(probes) == len(creates) == len(records) == 3,
            "IMMEDIATE requires present fences and three surface and native mode checks")
    start = 0
    for probe, create, record in zip(probes, creates, records):
        require(probe[1] == "yes" and create[1] == "IMMEDIATE" and
                start <= probe.start() < create.start() < record.start(),
                "IMMEDIATE was not confirmed before each generation")
        start = record.end()
    return check_rebuild_chain(text, "immediate", retirement)


def check_rebuild_chain(text, mode, retirement):
    base_wsi = retirement.startswith("base WSI (")
    rejection = expected_mailbox_rejection(text, retirement) if mode == "mailbox" else None
    if rejection is not None:
        require(len(lines(text, re.escape(rejection))) == 1 and not lines(text, r"Swapchain generation .*")
                and not lines(text, ACQUIRED), "Unsupported MAILBOX was not rejected at swapchain creation")
        return {"mailboxRejected": True, "frames": []}
    records = read_swapchains(text, mode.upper())
    require(len(records) >= 3 and [int(record["generation"]) for record in records] == list(range(1, len(records) + 1)),
            "The chain did not create consecutive generations")
    dxgi = retirement == DXGI_RETIREMENT
    extents = [(int(record["width"]), int(record["height"])) for record in records]
    if dxgi or mode == "immediate":
        require(all(before != after for before, after in zip(extents, extents[1:])),
                "The chain did not resize the back buffers for each generation")
    frames = read_completed_frames(text)
    chain = lines(text, re.escape(REBUILD_CHAIN))
    require(len(chain) == 1 and records[2].start() < chain[0].start(), "Missing rebuild chain report")
    for generation in (1, 2):
        segment = text[records[generation - 1].end():records[generation].start()]
        presented = lines(segment, PRESENTED)
        require(len(lines(segment, ACQUIRED)) == 1 and len(presented) == 1 and int(presented[0]["generation"]) == generation,
                f"Generation {generation} was not presented exactly once before its replacement")
    after = [event.batch for event in frames if event.position > chain[0].start()]
    require(after and after[0] == "red" and after[-1] == "cyan", "The red then cyan frames did not follow the chain")

    released = read_releases(text)
    third = [match for match in lines(text, PRESENTED) if int(match["generation"]) == 3]
    require(third and all(generation in released for generation in (1, 2)),
            "Generation 3 did not present or an old generation was never released")
    require(all(event.image.generation in released and event.position < released[event.image.generation].start()
                for event in frames), "A generation was released before its last presentation")
    if base_wsi:
        # Neither old generation was acquired again, so only generation 3 can prove their presents done.
        require(all(released[generation]["reason"] == "reacquire proof" and
                    released[generation].start() > third[0].start() for generation in (1, 2)),
                "Base WSI did not release generations 1 and 2 by reacquire proof after generation 3 presented")
    elif dxgi:
        # The queue tail retires each generation inside its own rebuild.
        require(all(released[generation]["reason"] == DXGI_RETIREMENT and
                    released[generation].start() < records[generation].start() for generation in (1, 2)),
                "DXGI did not release generations 1 and 2 before publishing their replacements")
    else:
        require(all(released[generation]["reason"] == "present fences" for generation in (1, 2)),
                "Generations 1 and 2 were not released by their present fences")
    rejection_key = "immediateRejected" if mode == "immediate" else "mailboxRejected"
    return {rejection_key: False,
            "frames": [frame_record(image, value, batch) for _, image, value, batch in frames],
            "generationReleases": check_releases(text, retirement, old_in_run=True)}


def check_foreign_objects(text):
    records = read_swapchains(text, "FIFO")
    rejected = lines(text, re.escape(FOREIGN_REJECTED))
    require(len(rejected) == 1 and len(records) == 1 and rejected[0].start() < records[0].start(),
            "Foreign objects were not all rejected before the swapchain was created")
    frames = read_completed_frames(text)
    colors = [event.batch for event in frames]
    require(colors and colors[0] == "red" and colors[-1] == "cyan" and "red" not in colors[1:],
            "The red then cyan frames did not follow the rejections")
    return {"frames": [frame_record(image, value, batch) for _, image, value, batch in frames]}


def check_rebuild_fault(text, retirement):
    operation, code = NATIVE_WAIT_FAULTS[NATIVE_REBUILD]
    context = "retired swapchain presents"
    fault = read_native_wait_fault(text, NATIVE_REBUILD)
    records = read_swapchains(text, "FIFO")
    require([int(record["generation"]) for record in records] == [1, 2], "The rebuild did not create generation 2")
    frames = read_completed_frames(text)
    error = lines(text, rf"{operation}: {context} \(VkResult {code}\)")
    require(frames and frames[0].batch == "red" and frames[0].image.generation == 1 and len(error) == 1 and
            frames[0].position < fault.start() < error[0].start() < records[1].start(),
            "The rebuild did not report the failed collection after the first frame")
    after = [event for event in frames if event.position > records[1].start()]
    evidence = {"frames": [frame_record(image, value, batch) for _, image, value, batch in frames],
                "nativeWaitFault": {"operation": operation, "returnedVkResult": code}}
    recovered = lines(text, re.escape(REBUILD_RECOVERED))
    colors = [event.batch for event in after]
    require(len(recovered) == 1 and colors and colors[0] == "red" and colors[-1] == "cyan" and
            all(event.image.generation == 2 for event in after) and after[-1].position < recovered[0].start(),
            "Generation 2 did not present red then cyan after the failed collection")
    evidence["generationReleases"] = check_releases(text, retirement, old_in_run=True, before=recovered[0].start())
    return evidence

def expected_exit_code(case, text=None, retirement=None):
    if retirement == DXGI_RETIREMENT and case == "rebuild-chain-mailbox":
        return 0  # The DXGI test program reports its MAILBOX rejection as a pass.
    if case in ("rebuild-chain-mailbox", IMMEDIATE):
        if text is None:
            return None  # Decided by this run's native capability evidence.
        if case == IMMEDIATE:
            return MODE_REJECTED if expected_immediate_rejection(text, retirement) else 0
        return int(expected_mailbox_rejection(text, retirement) is not None)
    return int(case == NATIVE_SHUTDOWN)


def check_case(text, case, exit_code, retirement):
    require(case in CASES, f"Unknown swapchain test case: {case}")
    dxgi = retirement == DXGI_RETIREMENT
    require(not dxgi or case in DXGI_CASES, f"{case} requires the Vulkan backend")
    expected = expected_exit_code(case, text, retirement)
    require(exit_code == expected, f"Expected test exit {expected}, got {exit_code}")

    if case in CANCELLATION_CASES and dxgi:
        evidence = check_dxgi_cancellation(text, *CANCELLATION_CASES[case])
    elif case in CANCELLATION_CASES:
        evidence = check_cancellation(text, *CANCELLATION_CASES[case], retirement)
    elif dxgi and case in REBUILD_CHAIN_CASES:
        evidence = check_dxgi_rebuild(text, REBUILD_CHAIN_CASES[case])
    elif case == IMMEDIATE:
        evidence = check_immediate(text, retirement)
    elif case in REBUILD_CHAIN_CASES:
        evidence = check_rebuild_chain(text, REBUILD_CHAIN_CASES[case], retirement)
    elif case == FOREIGN_OBJECTS:
        evidence = check_foreign_objects(text)
    elif case == NATIVE_REBUILD:
        evidence = check_rebuild_fault(text, retirement)
    else:
        evidence = check_shutdown_fault(text)
    check_teardown(text)
    retained = sorted(match[1] for match in lines(text, RETAINED))
    require(not retained, f"Teardown retained {retained} native objects until exit")
    evidence["retainedUntilExit"] = retained
    if "generationReleases" not in evidence:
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


def waits_for_present(wait, fence):
    return (wait.fields("pFences[0]") == [fence] and wait.field("fenceCount") == "1"
            and not wait.fields("pFences[1]") and wait.field("waitAll") in ("1", "VK_TRUE"))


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
    waits = [call for call in api_calls(text, "vkWaitForFences") if waits_for_present(call, fence)]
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


def check_rebuild_api_dump(text, mode, frames, retirement):
    creates = api_calls(text, "vkCreateSwapchainKHR")
    destroys = api_calls(text, "vkDestroySwapchainKHR")
    if not frames:
        require(not creates and not destroys and not api_calls(text, "vkAcquireNextImageKHR") and
                not api_calls(text, "vkQueuePresentKHR"),
                "Rejected present mode reached native swapchain creation or acquisition")
        return {"swapchainCreates": 0}
    base_wsi = retirement.startswith("base WSI (")
    require(mode == "fifo" if base_wsi else retirement.endswith(" present fences"),
            "Only FIFO can use base WSI retirement")
    records = read_swapchains(text, mode.upper())
    released = read_releases(text)
    require(len(creates) == len(records) == len(destroys) == len(released) >= 3,
            "Native swapchain lifetimes do not match the rebuild chain")
    ends = []
    for i, (create, record) in enumerate(zip(creates, records)):
        require(create.result == VK_SUCCESS and create.position < record.start() and
                create.field("presentMode") == f"VK_PRESENT_MODE_{mode.upper()}_KHR",
                "Native swapchain present mode differs from the requested mode")
        require((create.field("width"), create.field("height")) == (record["width"], record["height"]) and
                create.field("surface") == creates[0].field("surface") and
                create.field("device") == creates[0].field("device"), "Native extent, surface or device changed")
        if i:
            require(records[i - 1].end() < create.position < ends[-1] and
                    create.field("oldSwapchain") == creates[i - 1].field("pSwapchain"),
                    "Native replacement did not name the live predecessor")
        # Handles can be recycled after destruction.
        end = next((d.position for d in destroys if d.position > create.position and
                    d.field("swapchain") == create.field("pSwapchain")), None)
        require(end is not None and end not in ends, "Missing or shared swapchain destruction")
        # The backend emits the release record after destroying the native generation.
        require(i + 1 in released and end < released[i + 1].start(),
                f"Generation {i + 1} reported release before native destruction")
        ends.append(end)

    presents = api_calls(text, "vkQueuePresentKHR")
    reports = lines(text, PRESENTED)
    require(len(presents) == len(frames) == len(reports), "Missing native or host presentation records")
    waits = api_calls(text, "vkWaitForFences")
    resets = api_calls(text, "vkResetFences")
    retired = api_calls(text, "vkDestroyFence")
    fences = []
    for i, (present, frame, report) in enumerate(zip(presents, frames, reports)):
        index = frame["generation"] - 1
        require(present.result in VK_ACCEPTED and (not i or reports[i - 1].end() < present.position)
                and present.position < report.start() and int(report["generation"]) == frame["generation"],
                "Native presentation does not match the successful host report")
        require(0 <= index < len(records) and records[index].end() < present.position and
                report.end() < ends[index] and (index + 1 == len(creates) or report.end() < creates[index + 1].position)
                and present.field("pSwapchains[0]") == creates[index].field("pSwapchain"),
                "Native presentation used the wrong generation")
        # VkPresentInfoKHR and its optional fence extension each name one swapchain.
        require(present.fields("swapchainCount") == (["1"] if base_wsi else ["1", "1"]),
                "Unexpected swapchain or present fence count")
        if base_wsi:
            require(not present.fields("pFences[0]"), "Base WSI unexpectedly used a present fence")
            continue
        fence = present.field("pFences[0]")
        require(not re.fullmatch(r"(?:0x)?0+|NULL", fence), "Missing present fence")
        destroy = next((d.position for d in retired if d.position > present.position and d.field("fence") == fence), None)
        require(destroy is not None and destroy < ends[index], "Present fence outlived its swapchain")
        reuse = next((p.position for p in presents[i + 1:] if p.position < destroy and
                      p.fields("pFences[0]") == [fence]), None)
        reset = next((r for r in resets if present.position < r.position < destroy and
                      r.fields("pFences[0]") == [fence]), None)
        if reset:
            require(reset.result == VK_SUCCESS and reset.field("fenceCount") == "1",
                    "Expected a successful single-fence reset")
        require(reuse is None or (reset and reset.position < reuse), "Present fence was reused without a reset")
        deadline = reset.position if reset else destroy
        require(any(report.end() < w.position < deadline and waits_for_present(w, fence) and
                    w.result == VK_SUCCESS for w in waits), "Present fence not confirmed before reset or destruction")
        fences.append(fence)
    return {"swapchainCreates": len(creates), "presentMode": mode, "presentFences": fences}


def check_case_api_dump(text, case, frames, retirement):
    calls = check_api_dump(text, frames, max_command_pools=MAX_COMMAND_POOLS)
    if case in REBUILD_CHAIN_CASES:
        calls.update(check_rebuild_api_dump(text, REBUILD_CHAIN_CASES[case], frames, retirement))
    else:
        creates = api_calls(text, "vkCreateSwapchainKHR")
        require(len(creates) == len(lines(text, SWAPCHAIN)) and
                all(call.field("presentMode") == "VK_PRESENT_MODE_FIFO_KHR" for call in creates),
                "Expected native FIFO presentation on every generation")
    if case in NATIVE_WAIT_FAULTS:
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
        run["expectedTestExitCode"] = expected_exit_code(case, text, retirement)
    if args.backend == "d3d12":
        run["validation"] = check_d3d12_validation(text, case)
    else:
        run["observedDeviceLayers"] = check_layers(text, run["mode"])
    evidence = check_case(text, case, result.returncode, retirement)
    run.update(evidence)
    if run["mode"] == "api-dump":
        run["realVulkanCalls"] = check_case_api_dump(text, case, evidence["frames"], retirement)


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
    retirement = DXGI_RETIREMENT if d3d12 else None
    cases = {case: {"arguments": scenario_arguments(case, args),
                    "expectedTestExitCode": expected_exit_code(case, retirement=retirement)} for case in offered}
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
