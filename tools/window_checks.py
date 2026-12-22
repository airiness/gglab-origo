"""Input, swapchain log, Vulkan trace and manifest checks shared by the window runners."""

import hashlib
import json
import os
import re
import subprocess
import sys
import tempfile
import time
from typing import NamedTuple
import uuid

from tools.vulkan_layers import layer_settings

_IMAGE_ID = r"acquisition (?P<acquisition>\d+), generation (?P<generation>\d+), image (?P<index>\d+)"
ACQUIRED = "Acquired window image: " + _IMAGE_ID
CLEANUP = (r"cleanup: " + _IMAGE_ID + r", graphics timeline (?P<timeline_value>\d+), "
           r"present (?P<status>accepted|suboptimal|out of date)")
_PRESENTATION_FIELDS = (r"image (?P<index>\d+), graphics timeline (?P<timeline_value>\d+), "
                        r"generation (?P<generation>\d+), acquisition (?P<acquisition>\d+)")
PRESENTED = r"Presented (?P<batch>red|cyan|triangle): " + _PRESENTATION_FIELDS
OUT_OF_DATE = r"Present out of date \((?P<batch>red|cyan|triangle)\): " + _PRESENTATION_FIELDS
SWAPCHAIN = (r"Swapchain generation (?P<generation>\d+): (?P<width>\d+)x(?P<height>\d+), "
             r"(?P<format>[^,]+), (?P<image_count>\d+) images, (?P<mode>FIFO|MAILBOX|IMMEDIATE)")
RELEASED = (r"Released swapchain generation (?P<generation>\d+): "
            r"(?P<reason>present fences|reacquire proof|no queued present|DXGI queue tail|shutdown)")
VK_SUCCESS = "VkResult VK_SUCCESS (0)"
VK_ACCEPTED = (VK_SUCCESS, "VkResult VK_SUBOPTIMAL_KHR (1000001003)")


def require(condition, message):
    if not condition:
        raise ValueError(message)


class WindowDriver:
    """Synchronize input with a child process's newline-delimited window diagnostics."""

    def __init__(self, process, stream, window, prefix, *, frame_event, frames_per_action, poll_interval):
        self.process = process
        self.stream = stream
        self.window = window
        self.records = []
        self.lines = []
        self._prefix = prefix
        self._frame_event = frame_event
        self._frames_per_action = frames_per_action
        self._poll_interval = poll_interval

    def collect(self):
        while True:
            offset = self.stream.tell()
            line = self.stream.readline()
            if not line.endswith(b"\n"):
                # A writer can be partway through a UTF-8 character or JSON record.
                self.stream.seek(offset)
                return
            text = line.decode("utf-8", errors="replace").strip()
            if text.startswith(self._prefix):
                self.records.append(json.loads(text[len(self._prefix):]))
            else:
                self.lines.append(text)

    def wait(self, description, predicate, timeout=10):
        deadline = time.monotonic() + timeout
        while time.monotonic() < deadline:
            self.collect()
            result = predicate()
            if result:
                return result
            require(self.process.poll() is None,
                    f"Child exited with {self.process.returncode} while waiting for {description}")
            time.sleep(self._poll_interval)
        raise ValueError(f"timed out waiting for {description}")

    def event(self, kind, start=0, match=lambda _: True):
        return next((record for record in self.records[start:]
                     if record["event"] == kind and match(record)), None)

    def wait_frames(self, start, name):
        # Let the input queue consume both edges before issuing another action.
        self.wait(f"output after {name}", lambda: sum(
            event["event"] == self._frame_event for event in self.records[start:]
        ) >= self._frames_per_action)

    def click(self, name, point=None, *, separate_edges=False):
        self.collect()
        if point is None:
            control = next((r for r in reversed(self.records)
                            if r["event"] == "control" and r["name"] == name), None)
            require(control, f"missing ImGui control {name}")
            x0, y0, x1, y1 = control["rect"]
            point = (int((x0 + x1) / 2), int((y0 + y1) / 2))

        if separate_edges:
            # Resolve hover, press and capture loss on release on distinct frames.
            self.window.wheel(*point, delta=0)
            self.wait_frames(len(self.records), name + " hover")
            start = len(self.records)
            self.window.press(*point)
            self.wait_frames(start, name + " press")
            self.window.release(*point)
            self.wait_frames(len(self.records), name)
        else:
            start = len(self.records)
            self.window.click(*point)
            self.wait_frames(start, name)
        return start


def lines(text, pattern):
    return list(re.finditer(f"^{pattern}$", text, re.MULTILINE))


def read_swapchains(text, mode):
    records = lines(text, SWAPCHAIN)
    require(records and len(records) == len(lines(text, r"Swapchain generation .*")) and
            all(record["mode"] == mode for record in records),
            f"Expected every swapchain generation to use the requested present mode {mode}")
    return records


def read_identity(text, backend="vulkan"):
    def one(pattern, field):
        found = lines(text, pattern)
        require(len(found) == 1, f"Expected one {field} record")
        return found[0].groups()

    configuration, = one(r"Build configuration: (.+)", "build configuration")
    retirement, = one(r"Swapchain retirement: (.+)", "swapchain retirement")
    if backend == "d3d12":
        name, luid = one(r"Selected adapter: (.+) \(luid:([0-9a-f]{16})\)", "selected adapter")
        require(retirement == "DXGI queue tail", "Expected DXGI queue-tail retirement")
        runtime = {}
        for key, label in (("agilityPackage", "Agility SDK package"),
                           ("requestedSdkVersion", "Requested D3D12SDKVersion"),
                           ("sdkVersion", "Loaded D3D12SDKVersion"),
                           ("coreVersion", "D3D12Core version"), ("corePath", "D3D12Core path")):
            runtime[key], = one(re.escape(label) + r": (.+)", label)
        level, = one(r"D3D12 feature level: (\d+_\d+)", "D3D12 feature level")
        return configuration, {"backendKind": backend, "name": name, "luid": luid,
                               "featureLevel": level, "runtime": runtime}, retirement

    name, device_uuid = one(r"Selected adapter: (.+) \(([0-9a-fA-F-]{36})\)", "selected adapter")
    api, = one(r"Vulkan API: (\d+\.\d+\.\d+)", "Vulkan API")
    driver_version, = one(r"Driver version \(raw\): (\d+)", "driver version")
    driver = lines(text, r"Driver: (.+)")
    family, = one(r"Graphics/present queue family: (\d+)", "graphics/present queue family")
    require(retirement.startswith("base WSI (") or
            retirement in ("VK_EXT_swapchain_maintenance1 present fences",
                           "VK_KHR_swapchain_maintenance1 present fences"),
            f"Unrecognized swapchain retirement path: {retirement}")
    device = {"name": name, "uuid": str(uuid.UUID(device_uuid)), "apiVersion": api,
              "driverVersionRaw": int(driver_version), "driver": driver[0][1] if driver else None,
              "graphicsPresentQueueFamily": int(family)}
    return configuration, device, retirement


class ImageRecord(NamedTuple):
    acquisition: int
    generation: int
    index: int


class Presentation(NamedTuple):
    position: int
    image: ImageRecord
    timeline_value: int
    batch: str


def read_image(match):
    return ImageRecord(int(match["acquisition"]), int(match["generation"]), int(match["index"]))


def read_acquisitions(text):
    images = [read_image(match) for match in lines(text, ACQUIRED)]
    acquisitions = [image.acquisition for image in images]
    require(acquisitions and acquisitions == sorted(set(acquisitions)),
            "Acquisition identifiers are missing, duplicated or out of order")
    return images


def read_presentations(text):
    events = []
    for match in lines(text, CLEANUP):
        require(match["status"] in ("accepted", "suboptimal"), "Cleanup present did not return an image")
        events.append(Presentation(match.start(), read_image(match), int(match["timeline_value"]), "cleanup"))
    for match in lines(text, PRESENTED) + lines(text, OUT_OF_DATE):
        events.append(Presentation(match.start(), read_image(match), int(match["timeline_value"]), match["batch"]))
    return sorted(events)

def frame_record(image, value, color):
    acquisition, generation, index = image
    return {"acquisition": acquisition, "generation": generation, "imageIndex": index,
            "graphicsTimelineValue": value, "batch": color}


def read_completed_frames(text):
    acquisitions = read_acquisitions(text)
    presentations = read_presentations(text)
    require([event.image for event in presentations] == acquisitions,
            "Each acquired image must have one matching cleanup or present in acquire order")
    require([event.timeline_value for event in presentations] == list(range(1, len(acquisitions) + 1)),
            "Graphics timeline did not advance once per returned image")
    acquire_records = lines(text, ACQUIRED)
    for i, event in enumerate(presentations):
        require(acquire_records[i].start() < event.position and
                (i + 1 == len(acquisitions) or event.position < acquire_records[i + 1].start()),
                "Image was not returned between its acquire and the next acquire")
    return presentations


def read_releases(text):
    released = lines(text, RELEASED)
    numbers = [int(match["generation"]) for match in released]
    require(len(set(numbers)) == len(numbers), "A swapchain generation was released twice")
    return {number: match for number, match in zip(numbers, released)}


def check_releases(text, retirement, old_in_run=False, before=None):
    """Each generation is released once, by the device's path, and the current one at shutdown."""
    records = lines(text, SWAPCHAIN)
    created = {int(record["generation"]): record.start() for record in records}
    released = read_releases(text)
    require(sorted(released) == sorted(created), "Each swapchain generation must be released exactly once")
    if retirement == "DXGI queue tail":
        proof = "DXGI queue tail"
    else:
        proof = "reacquire proof" if retirement.startswith("base WSI (") else "present fences"
    current = max(created, default=0)
    for generation, match in released.items():
        reason = match["reason"]
        require(reason in (proof, "no queued present", "shutdown"),
                f"Generation {generation} was released by {reason} on a {retirement} device")
        require(created[generation] < match.start(), "A generation was released before it was created")
        if generation == current:
            require(reason == "shutdown", "The current generation was released before shutdown")
            if before is not None:
                require(match.start() > before, "Released the current generation before close")
        elif old_in_run:
            require(reason != "shutdown" and (before is None or match.start() < before),
                    f"Old generation {generation} was not released while the window still presented")
        if retirement == "DXGI queue tail" and generation < current:
            require(reason == proof and match.start() < created[generation + 1],
                    f"DXGI kept generation {generation} after publishing its replacement")
    return [{"generation": generation, "release": released[generation]["reason"]} for generation in sorted(released)]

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


def check_api_dump(text, frames, *, max_command_pools):
    acquire_calls = api_calls(text, "vkAcquireNextImageKHR")
    out_of_date = "VkResult VK_ERROR_OUT_OF_DATE_KHR (-1000001004)"
    acquired = [call for call in acquire_calls if call.result in VK_ACCEPTED]
    submits = api_calls(text, "vkQueueSubmit2")
    presents = api_calls(text, "vkQueuePresentKHR")
    waits = api_calls(text, "vkWaitSemaphores")
    renders = api_calls(text, "vkCmdBeginRendering")
    resets = api_calls(text, "vkResetCommandPool")
    pools = api_calls(text, "vkCreateCommandPool")
    require(len(acquired) == len(lines(text, ACQUIRED)) and len(submits) == len(presents) == len(frames),
            "Real acquire, submit or present count differs from the reported window work")
    require(all(call.result == VK_SUCCESS for call in submits + waits), "A real submit or wait failed")
    stale = {int(match["acquisition"]) for match in lines(text, OUT_OF_DATE)}
    require(all(call in acquired or call.result in ("VkResult VK_NOT_READY (1)", "VkResult VK_TIMEOUT (2)", out_of_date)
                for call in acquire_calls), "An unexpected real acquire failure occurred")
    require(len(pools) <= max_command_pools,
            f"Created {len(pools)} command pools; this test permits {max_command_pools}")

    colors = {"red": [1, 0, 0, 1], "cyan": [0, 1, 1, 1], "triangle": [0, 0, 0, 1],
              "cleanup": [0, 0, 0, 1]}
    timeline = None
    for i, (image, submit, present, frame) in enumerate(zip(acquired, submits, presents, frames)):
        value = str(frame["graphicsTimelineValue"])
        require(present.result == out_of_date if frame["acquisition"] in stale else present.result in VK_ACCEPTED,
                "Native presentation result differs from the host report")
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

def read_log(path):
    return "\n".join(path.read_text(encoding="utf-8", errors="replace").splitlines()) + "\n"

def record_identity(args, report, run, configuration, device, retirement):
    run.update(configuration=configuration, swapchainRetirement=retirement)
    if "luid" in device:
        run["deviceLuid"] = device["luid"]
        identity = f"luid:{device['luid']}"
    else:
        identity = run["deviceUuid"] = device["uuid"]
    require(not args.adapter or identity == str(args.adapter), "Process selected a different adapter")
    require(report["build"].setdefault("configuration", configuration) == configuration and
            report.setdefault("device", device) == device and report.setdefault("swapchainRetirement", retirement) == retirement,
            "Device, build configuration or swapchain retirement path changed across cases")

def write_manifest(path, report):
    with tempfile.NamedTemporaryFile(mode="w", dir=path.parent, delete=False, encoding="utf-8") as stream:
        json.dump(report, stream, indent=2, ensure_ascii=False)
        stream.write("\n")
    os.replace(stream.name, path)

def run_suite(args, executable, suite, cases, run_case, exit_code_key, *,
              layer_environments=None, desktop_pixels=False):
    args.output.mkdir(parents=True)
    manifest = args.output / "manifest.json"
    if layer_environments is None:
        modes = ("sync", "api-dump") if args.api_dump else ("sync",)
        layer_environments = {mode: layer_settings(mode) for mode in modes}
    executable = executable.resolve()
    selected = tuple(dict.fromkeys(args.case or cases))
    report = {"schemaVersion": 1, "suite": suite, "status": "running",
              "build": {"executable": str(executable)},
              "requestedAdapter": str(args.adapter) if args.adapter else "auto",
              "timeoutSeconds": args.timeout,
              "notRun": ([] if desktop_pixels else ["desktop-pixels"]) + ["offscreen"] +
                        [case for case in cases if case not in selected],
              "layerEnvironment": layer_environments, "runs": []}
    for mode in layer_environments:
        for case in selected:
            report["runs"].append({"case": case, "mode": mode, "status": "not-run",
                                   "log": f"{case}.{mode}.log", **cases[case]})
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
                run[exit_code_key] = None
                run["error"] = f"Process timed out after {args.timeout:g} seconds"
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
