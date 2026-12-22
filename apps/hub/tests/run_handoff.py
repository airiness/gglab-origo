"""Exercise in-process window handoff on an interactive Windows desktop."""

import argparse
from contextlib import contextmanager
import ctypes as c
from ctypes import wintypes as w
import json
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile
import time

ROOT = Path(__file__).resolve().parents[3]
sys.path.insert(0, str(ROOT / "apps/viewer/tests"))
sys.path.insert(0, str(ROOT))
from courtyard_reference import verify_courtyard_data
from run_courtyard_capture import VIEW_FIELDS, adapter_id, verify_view
from run_measurement import frame_period_ns
from run_window_check import Driver
from viewer_test_support import PREFIX, validation_evidence, verify_work
from tools.d3d12_diagnostics import D3D12_DEBUG_ENV
from tools.vulkan_layers import layer_environment, layer_settings
from tools.win32_window import MK_LBUTTON, WM_QUIT, Win32Window, bind, check
from tools.window_checks import read_releases

USER32 = c.WinDLL("user32", use_last_error=True)
is_window = bind(USER32, "IsWindow", w.BOOL, w.HWND)
post_thread = bind(USER32, "PostThreadMessageW", w.BOOL, w.DWORD, w.UINT, w.WPARAM, w.LPARAM)


def require(condition, message):
    if not condition:
        raise RuntimeError(message)


def verify_runtime(run, root):
    requested = re.findall(r"^Requested D3D12SDKVersion: (\d+)$", run, re.M)
    loaded = re.findall(r"^Loaded D3D12SDKVersion: (\d+)$", run, re.M)
    paths = re.findall(r"^D3D12Core path: (.+)$", run, re.M)
    require(len(requested) == 1 and requested == loaded,
            f"Hub SDK version mismatch: requested {requested}, loaded {loaded}")
    require(len(paths) == 1 and (root / "D3D12" / "D3D12Core.dll").samefile(paths[0]),
            f"Hub did not load the deployed D3D12Core.dll: {paths}")


def viewer_arguments(backend, mode, detailed):
    args = ["--backend", backend]
    if mode == "courtyard":
        args.extend(("--courtyard", "--animation-time", "2"))
    elif mode == "raster-fixture":
        args.append("--raster-fixture")
    else:
        args.extend(("--courtyard-shot", mode))
    if detailed:
        args.extend(("--geometry-work", "detailed:auto"))
    return [*args, "--window-diagnostics"]


def verify_overview(records, backend):
    device, = [r for r in records if r["event"] == "device"]
    require(device["backend"] == backend, "Wrong Viewer device backend")
    settlement, = [r for r in records if r["event"] == "work-settlement"]
    require(settlement["pendingAtClose"] > 0 and settlement["pending"] == 0
            and settlement["canDestroy"] and not settlement["terminal"],
            f"Viewer did not drain in-flight work on close: {settlement}")
    require(records[-1] == {"event": "complete", "status": "passed"}
            and all(r["event"] not in ("window-publication", "geometry-work")
                    for r in records[records.index(settlement) + 1:]),
            "Viewer work outlived settlement or shutdown failed")

    frames = {r["sequence"]: r for r in records if r["event"] == "window-publication"}
    delivered = verify_work(records, "detailed:auto")
    require(settlement["pendingAtClose"] <= len(delivered)
            and all(frame["geometryWorkStatus"] in ("Submitted", "BudgetFull")
                    for frame in frames.values()), "Fixed shot skipped requested geometry work")
    presented = False
    reference = None
    for work in delivered:
        frame = frames[work["sequence"]]
        verify_view(frame, "overview")
        verify_courtyard_data(work, "overview")
        require(not frame["animationPlaying"] and frame["rasterDraws"] == 25
                and work["inspection"] == "Detailed"
                and work["testedInstances"] == work["passedInstances"] == 9
                and work["requestedCount"] == work["effectiveCount"] == work["capacity"] == 25
                and len(work["fixed"]) == len(work["list"]) == len(work["checks"]) == 25
                and all(check["status"] == 1 for check in work["checks"]),
                "Expected a full, unedited Detailed overview")
        # Append order may vary. Keep each check paired with the list item it consumed.
        items = sorted(zip(work["list"], work["checks"]),
                       key=lambda pair: (pair[1]["instanceSlot"], pair[1]["sectionIndex"]))
        signature = ([frame[k] for k in VIEW_FIELDS], work["worldToClip"], work["fixed"], items)
        if reference is None:
            reference = signature
        require(signature == reference, "Detailed work changed between identical fixed shots")
    submitted = {work["sequence"] for work in delivered}
    for output in records:
        if output["event"] != "window-output" or output["status"] != "presented":
            continue
        sequence = output["sceneSubmissionSequence"]
        frame = frames[sequence]
        require(output["scene"] == frame["scene"] and output["colorRevision"] == frame["colorRevision"]
                and output["sceneSubmissionPoint"] == frame["point"] < output["outputSubmissionPoint"]
                and output["extent"] == frame["extent"] and output["presentExport"]
                and output["draws"] == 0, "Presented the wrong fixed-shot scene")
        presented |= sequence in submitted
    require(presented, "No presented overview had a matching work delivery")
    return adapter_id(device), reference


def standalone_overview(args, backend, env):
    viewer = args.hub.with_name("origo-viewer.exe").resolve()
    log = args.output / "work-cli.log"
    with log.open("wb") as stream, log.open("rb") as reader, subprocess.Popen(
            [viewer, *viewer_arguments(backend, "overview", True)],
            stdout=stream, stderr=subprocess.STDOUT,
            env=env, cwd=args.output) as child:
        try:
            driver = Driver(child, reader, False)
            driver.wait("standalone Viewer", driver.window.find)
            driver.wait("standalone overview", lambda: driver.event(
                "window-output", match=lambda entry: entry["status"] == "presented"))
            driver.finish()
        finally:
            if child.poll() is None:
                child.kill()
    validation_evidence(log.read_text(encoding="utf-8", errors="replace"),
                        backend, args.strict_validation)
    return verify_overview(driver.records, backend)


def read_tail(log, offset):
    # Long measurements can precede the current Hub. Never rescan those exports per click.
    with log.open("rb") as stream:
        stream.seek(offset)
        return stream.read().decode("utf-8", errors="replace").replace("\r\n", "\n")


def hub_frame(window, text):
    # Only use complete frames from the current Hub window at its current client extent.
    width, height = window.client_extent()
    frames = [line for line in text.rsplit(" begin Hub\n", 1)[-1].split("\n")[:-1]
              if line.startswith("Frame ") and f" extent {width}x{height} passes 2 " in line]
    require(frames, f"No presented Hub controls at {width}x{height}")
    return frames[-1]


def click_control(window, log, name, wait=None, *, double=False, offset=0):
    text = read_tail(log, offset)
    frame = hub_frame(window, text)
    width, height = window.client_extent()
    rect = re.search(rf" {re.escape(name)}=(-?\d+),(-?\d+),(-?\d+),(-?\d+)\b", frame)
    require(rect, f"Missing Hub control {name} in {frame}")
    x0, y0, x1, y1 = map(int, rect.groups())
    require(0 <= x0 < x1 <= width and 0 <= y0 < y1 <= height, f"Clipped {name}: {rect.group()}")
    for _ in range(2 if double else 1):
        window.click((x0 + x1) // 2, (y0 + y1) // 2)
    if wait:
        # Allow both button edges and the next popup layout to reach ImGui.
        count = text.count("passes 2")
        wait(lambda current: current.count("passes 2") >= count + 5, name)


def backend_name(backend):
    return "D3D12" if backend == "d3d12" else "Vulkan"


def check_releases(text, generation):
    releases = read_releases(text)
    last = max(releases, default=0)
    require(last >= generation and sorted(releases) == list(range(1, last + 1))
            and releases[last]["reason"] == "shutdown", f"Incomplete swapchain teardown: {releases}")
    return [releases[n]["reason"] for n in range(1, last + 1)]


def check_hub_frames(part, run):
    frames = re.findall(r"^Frame (\d+) generation (\d+) extent .* startNs=(\d+)$", part, re.M)
    require(frames and len(frames) == len(re.findall(r"^Frame ", part, re.M)),
            "Missing Hub frame start")
    require(frames[0][1] == "1", "Missing fresh Hub swapchain")
    # A restore can start a new timing baseline. Check each uninterrupted generation.
    period_ns = frame_period_ns(60)
    intervals = []
    for previous, current in zip(frames, frames[1:]):
        require(int(current[0]) > int(previous[0]), "Repeated Hub output submission")
        if previous[1] == current[1]:
            intervals.append(int(current[2]) - int(previous[2]))
    require(intervals and min(intervals) >= period_ns, "Hub exceeded its 60 Hz frame limit")
    run.update(firstPoint=int(frames[0][0]), generation=int(frames[-1][1]),
               intervals=len(intervals), shortestIntervalNs=min(intervals))


def verify_log(log, runs, strict, root, case):
    # JSON evidence was checked on the live, per-launch driver. Keep the native lines
    # together for layer checks; a later run must not supply a missing signal.
    with log.open(encoding="utf-8", errors="replace") as stream:
        text = "".join(line for line in stream if not line.startswith(PREFIX))
    markers = list(re.finditer(r"^Hub run (\d+) (begin|end) (\w+)(.*)$", text, re.M))
    expected = [(str(i), edge, run["app"]) for i, run in enumerate(runs, 1)
                for edge in ("begin", "end")]
    if case == "missing":
        expected.pop()  # Returning to a Hub with its own missing shader aborts dispatch.
    actual = [m.groups()[:3] for m in markers]
    require(actual == expected, f"Unexpected handoff order: {actual}, expected {expected}")
    require(text.count("Hub launch ") == sum(r["app"] != "Hub" for r in runs),
            "Unexpected launch count")
    require(("Hub closed" in text) == (case != "missing"), "Unexpected Hub shutdown")
    for i, run in enumerate(runs):
        app, backend = run["app"], run["backend"]
        name = backend_name(backend)
        first = markers[2 * i]
        end = markers[2 * i + 1] if 2 * i + 1 < len(markers) else None
        part = text[first.end():end.start() if end else None]
        try:
            if app == "Hub":
                require(f"Hub request backend={name} adapter=auto" in part, "Wrong Hub request")
                if backend == "d3d12":
                    verify_runtime(part, root)
                if end:
                    require(f"Origo Hub | {name} |" in part, "Wrong Hub device")
                    check_hub_frames(part, run)
                    require(run["firstPoint"] == runs[0]["firstPoint"], "Hub reused a graphics timeline")
                else:
                    require("Origo Hub (shader):" in part and "ImGui.orsc" in part,
                            "Hub rebuild did not report the missing overlay")
            else:
                require("Hub launch " + run["command"] in part.splitlines(), "Wrong launch arguments")
                failed = case == "missing" and i == 1
                result = (f" exit={int(failed)} threadQuit={int(case == 'quit')} "
                          f"cleanupFailed=0 backend={name} adapter=")
                require(end[4] == result + run.get("adapter", ""), f"Wrong result: {end[4]}")
                if app == "Console":
                    require(f"{name} adapters: " in part, "Console favorite did not enumerate")
                    continue
                if failed:
                    require("cannot open required scene shader" in part and "Geometry.orsc" in part,
                            "Viewer did not report the missing scene shader")
            if "generation" in run or end is None:
                run["releases"] = check_releases(part, run.get("generation", 1))
            run["validation"] = validation_evidence(part, backend, strict)
        except (RuntimeError, ValueError) as error:
            raise RuntimeError(f"{log}, run {i + 1} {app} ({backend}): {error}") from error


class Handoff:
    driver = Driver
    detailed = False

    def __init__(self, child, log, reader, root, backend):
        self.child = child
        self.log = log
        self.reader = reader
        self.settings = root / "origo-hub.json"
        self.backend = backend
        self.runs = []
        self.offset = 0
        self.previous = None
        self.owner = None
        self.saved = None
        self.courtyard = None
        self.open_hub()

    def wait(self, predicate, label):
        end = time.monotonic() + 25
        while not predicate(read_tail(self.log, self.offset)):
            if self.child.poll() is not None or time.monotonic() >= end:
                raise RuntimeError(f"Run {len(self.runs)} waiting for {label}, "
                                   f"exit={self.child.poll()}, see {self.log}")
            time.sleep(.04)

    def window(self, current):
        require(not self.previous or not is_window(self.previous),
                f"Previous window survived into run {len(self.runs)}")
        owner = current.thread_id()
        require(owner and (not self.owner or owner == self.owner), "Changed Hub dispatch thread")
        self.owner = owner
        self.previous = current.handle()
        self.runs[-1].update(hwnd=self.previous, thread=owner)

    def frame(self):
        return hub_frame(self.hub, read_tail(self.log, self.offset))

    def enter(self, *, repeat=False):
        count = read_tail(self.log, self.offset).count("passes 2")
        self.hub.enter(repeat=repeat)
        self.wait(lambda s: s.count("passes 2") >= count + 5, "no launch after Enter")

    def open_hub(self):
        self.runs.append({"app": "Hub", "backend": self.backend})
        self.hub = Win32Window(self.child.pid, "OrigoHubWindow")
        marker = f"Hub run {len(self.runs)} begin Hub"
        self.wait(lambda s: s.partition(marker)[2].count("passes 2") >= 5 and self.hub.find(), marker)
        self.window(self.hub)
        if not self.saved:
            self.hub.resize(808, 580)
            self.wait(lambda s: "extent 808x580 passes 2" in s, "resized Hub")
        else:
            # A held key must not launch the restored request on return.
            self.enter(repeat=True)
        rect = self.hub.outer_rect()
        placement = (rect.left, rect.top, self.hub.client_extent())
        require(not self.saved or self.saved == placement, f"Hub placement changed: {placement}")
        self.runs[-1]["placement"] = self.saved = placement

    def choose(self, *names, double=False):
        for name in names:
            click_control(self.hub, self.log, name, self.wait, double=double, offset=self.offset)

    def launch(self, app, backend, command, trigger):
        start = self.reader.seek(0, 2)
        if trigger == "enter":
            self.hub.enter()
        else:
            click_control(self.hub, self.log, trigger, double=trigger != "run", offset=self.offset)
        self.runs.append({"app": app, "backend": backend, "command": command})
        self.offset = start

    def viewer(self, mode, backend, trigger="run", *, detailed=False):
        command = " ".join(["origo-viewer.exe", *viewer_arguments(backend, mode, detailed)])
        self.launch("Viewer", backend, command, trigger)
        number = len(self.runs)
        app = self.driver(self.child, self.reader, False)
        marker = f"Hub run {number} begin Viewer"
        app.wait(marker, lambda: marker in app.lines and app.window.find() and app.event(
            "window-output", match=lambda e: e["status"] == "presented"), 25)
        self.window(app.window)
        initial = app.event("window-publication")
        device = app.event("device")
        require(device["backend"] == backend and initial["sequence"] == 1 and initial["scene"]
                and not any(run.get("scene") == initial["scene"] for run in self.runs)
                and app.event("window-output")["generation"] == 1,
                f"Run {number}: stale scene, swapchain or wrong Viewer device")
        self.runs[-1].update(mode=mode, scene=initial["scene"], device=device,
                             adapter=device["adapter"]["name"], firstPoint=initial["point"])
        if mode in ("courtyard", "raster-fixture"):
            require(app.window.client_extent() == (1000, 780) and initial["extent"] == [1000, 780]
                    and "shot" not in initial, "Interactive Viewer inherited a fixed shot or resize")
            if mode == "courtyard":
                require(initial["preset"] == "First World courtyard" and initial["directionalLight"]
                        and initial["animationPhaseSeconds"] == 2 and not initial["animationPlaying"]
                        and initial["rasterDraws"] == 25 and initial["geometryUploads"] == 5,
                        "Wrong interactive courtyard")
                state = (initial["worldToView"], initial["revision"], initial["point"])
                require(self.courtyard is None or state == self.courtyard,
                        f"Run {number}: previous camera, scene edits or device timeline survived reentry")
                self.courtyard = state
            else:
                require(initial["preset"] == "First World fixture" and not initial["directionalLight"]
                        and initial["rasterDraws"] == initial["triangles"] == 4
                        and initial["geometryBytes"] == 72, "Wrong Raster Fixture")
                app.probe_group(initial, 3)
        else:
            verify_view(initial, mode)
        return app

    def finish(self, app, *, quit=False, hub_failure=False):
        run = self.runs[-1]
        number = len(self.runs)
        self.offset = self.reader.tell()
        if quit:
            check(post_thread(self.owner, WM_QUIT, 0, 0), "PostThreadMessageW (WM_QUIT)")
        else:
            app.window.close()
        if quit or hub_failure:
            require(self.child.wait(timeout=25) == int(hub_failure), "Unexpected terminal exit")
            app.collect()
        else:
            app.wait(f"Viewer {number} complete", lambda: app.event("complete"), 25)
        require(app.records[-1] == {"event": "complete", "status": "passed"}
                and sum(e["event"] == "device" for e in app.records) == 1,
                f"Run {number}: stale device or failed shutdown")
        run["generation"] = check_publications(app.records, run["scene"])
        if hub_failure:
            self.runs.append({"app": "Hub", "backend": self.backend})
        elif not quit:
            self.open_hub()

    def exercise(self, app, mode, returning):
        if mode != "reverse-edited" and not returning:
            # Abandon a real orbit at close. Motion in the next window has no matching press.
            start = len(app.records)
            before = app.event("window-publication")["worldToView"]
            app.window.press(540, 230)
            app.window.move_pointer(625, 270, MK_LBUTTON)
            app.wait("orbit before close", lambda: app.event(
                "window-publication", start, lambda e: e["worldToView"] != before))
        self.finish(app)

    def check_pacing(self):
        # Wake the Hub faster than its frame limit without changing the launch selection.
        generation = int(self.frame().split()[3])
        for i in range(48):
            self.hub.move_pointer(40 + i, 20)
            time.sleep(.002)
        self.hub.minimize()
        self.wait(lambda s: "Minimized\n" in s, "Hub minimize")
        for i in range(12):
            self.hub.move_pointer(80 + i, 20)
            time.sleep(.002)
        self.hub.restore()
        self.wait(lambda s: s.partition("Restored\n")[2].count("passes 2") >= 3, "Hub restore")
        paused = read_tail(self.log, self.offset).partition("Minimized\n")[2].partition("Restored\n")[0]
        require("Frame " not in paused and int(self.frame().split()[3]) > generation,
                "Hub rendered while minimized or failed to rebuild after restore")

    def reenter(self, shot_backend):
        self.check_pacing()
        self.choose("courtyard", self.backend, "pause")
        if self.detailed:
            self.choose("work-detailed")
        self.choose("favorite")
        for mode, backend, trigger in (("courtyard", self.backend, "run"),
                                       ("raster-fixture", self.backend, "enter"),
                                       ("reverse-edited", shot_backend, "favorite.1"),
                                       ("courtyard", self.backend, "favorite.0")):
            number = len(self.runs) + 1
            try:
                if mode == "raster-fixture":
                    self.choose("fixture")
                elif mode == "reverse-edited":
                    self.choose("fixed-shot", backend, "camera", mode, "favorite")
                app = self.viewer(mode, backend, trigger, detailed=self.detailed)
                if trigger != "enter":
                    saved = json.loads(self.settings.read_bytes())
                    index = int(mode == "reverse-edited")
                    require(saved["last"] == saved["favorites"][index]
                            and saved["last"]["mode"] == mode
                            and saved["last"]["backend"] == backend_name(backend),
                            "Favorite not saved before entry")
                current = self.runs[-1]
                check_resize_and_input(app)
                self.exercise(app, mode, trigger == "favorite.0")
                check_settlement(app, current, self.detailed)
                del app
            except (RuntimeError, ValueError, KeyError, StopIteration, OSError) as error:
                raise RuntimeError(f"{self.log}, run {number} {mode} ({backend}): {error}") from error
        self.hub.close()


def check_publications(records, scene):
    pending = {}
    generation = 0
    for entry in records:
        event = entry["event"]
        if event == "window-publication":
            require(entry["scene"] == scene, "Publication belongs to a previous scene")
            pending[entry["sequence"]] = entry
        elif event in ("window-output", "window-no-output"):
            sequence = entry["sceneSubmissionSequence"]
            frame = pending.pop(sequence, None)
            require(frame and entry["scene"] == scene and frame["point"] == entry["sceneSubmissionPoint"]
                    and entry["colorRevision"] == frame["colorRevision"],
                    f"Output does not belong to scene {scene}, submission {sequence}")
            if event == "window-output":
                require(frame["point"] < entry["outputSubmissionPoint"] and entry["presentExport"]
                        and frame["extent"] == entry["extent"] and entry["generation"] >= generation
                        and entry["status"] in ("presented", "suboptimal", "out-of-date"),
                        f"Bad presentation in scene {scene}, submission {sequence}")
                generation = entry["generation"]
    require(not pending, f"Unsettled scene {scene} publications: {list(pending)}")
    return generation


def check_resize_and_input(app):
    initial = app.event("window-publication")
    start = len(app.records)
    app.window.move_pointer(720, 285, MK_LBUTTON)
    app.window.release(720, 285)
    app.wait_frames(start, "motion without a press")
    generation = app.event("window-output")["generation"]
    for extent in ([700, 420], initial["extent"]):
        start = len(app.records)
        app.window.resize(*extent)
        output = app.wait(f"rebuilt Viewer at {extent}", lambda: app.event(
            "window-output", start, lambda e: e["extent"] == extent and e["generation"] > generation
            and e["status"] == "presented"))
        generation = output["generation"]
        require(app.window.client_extent() == tuple(extent), "Wrong Viewer client size")
    require(all(e["worldToView"] == initial["worldToView"] for e in app.records
                if e["event"] == "window-publication"), "Viewer retained pointer capture or camera input")
    require(not any(e["event"].startswith(("profile-", "measurement-")) for e in app.records),
            "Viewer inherited a Profiler selection or measurement")


def check_settlement(app, run, detailed):
    work = verify_work(app.records, "detailed:auto" if detailed else None)
    if detailed:
        settlement, = [e for e in app.records if e["event"] == "work-settlement"]
        require(not settlement["pending"] and not settlement["terminal"] and settlement["canDestroy"]
                and settlement["pendingAtClose"] <= len(work)
                and not any(e["event"] in ("window-publication", "geometry-work", "window-output")
                            for e in app.records[app.records.index(settlement) + 1:]),
                f"Outstanding Viewer work: {settlement}")
        run["work"] = settlement
        if run["mode"] == "reverse-edited":
            verify_courtyard_data(work[0], run["mode"])
    if not detailed or run["mode"] == "reverse-edited":
        require(not any(e["event"].startswith(("measurement-", "profile-", "window-profile"))
                        for e in app.records), "Unexpected measurement or profile")
    if run["mode"] == "reverse-edited":
        require(not app.event("control") and all(e["draws"] == 0 for e in app.records
                if e["event"] == "window-output"), "Fixed shot inherited interactive UI")


def check_work(session, backend):
    session.choose("fixed-shot", backend, "work-detailed", "favorite")
    overviews = []
    for trigger in ("run", "favorite.0"):
        if overviews:
            session.choose("work-none")
        app = session.viewer("overview", backend, trigger, detailed=True)
        session.finish(app)
        overviews.append(verify_overview(app.records, backend))
        setup = json.loads(session.settings.read_bytes())
        require(setup["last"] == setup["favorites"][0] and setup["last"]["mode"] == "overview"
                and setup["last"]["geometryWork"] == "detailed"
                and "workCapacity" not in setup["last"], "Detailed favorite not saved")
    session.hub.close()
    return overviews


def check_missing(session, root):
    geometry = root / "shaders/SceneShaders/Geometry.orsc"
    hidden = geometry.with_suffix(".missing")
    geometry.rename(hidden)
    session.choose("courtyard", session.backend, "pause")
    session.launch("Viewer", session.backend, " ".join(
        ["origo-viewer.exe", *viewer_arguments(session.backend, "courtyard", False)]), "run")
    app = Driver(session.child, session.reader, False)
    app.wait("failed Viewer", lambda: any("Hub run 2 end Viewer" in s for s in app.lines), 25)
    device, = app.records
    require(device["event"] == "device" and device["backend"] == session.backend,
            "Failed Viewer used the wrong device")
    session.runs[-1]["adapter"] = device["adapter"]["name"]
    session.open_hub()
    frame = session.frame()
    require(" run-failure=" in frame and " settings-warning=" in frame,
            "Settings warning obscured the Viewer failure")
    require(session.settings.read_bytes() == b"{", "Hub replaced unreadable preferences")
    hidden.rename(geometry)
    session.choose("fixture")
    recovered = session.viewer("raster-fixture", session.backend)
    check_resize_and_input(recovered)
    # The Viewer has loaded its shaders. Only the next Hub should fail.
    overlay = root / "shaders/DevtoolsOverlay/ImGui.orsc"
    overlay.rename(overlay.with_suffix(".missing"))
    session.finish(recovered, hub_failure=True)
    require(session.settings.read_bytes() == b"{", "Recovery replaced unreadable preferences")


def settings_inputs(backend):
    def request(mode):
        return {"mode": mode, "backend": backend_name(backend), "adapter": "auto"}

    def encode(last, favorites, version=1):
        settings = {"version": version, "last": request(last), "otherAdapter": "luid:0123456789abcdef",
                    "favorites": [request(mode) for mode in favorites]}
        return json.dumps(settings, indent=3).encode() + b"\r\n"

    viewer, console = "raster-fixture", "console-list"
    retired = ("clear", "triangle", "menu")
    for mode in retired:
        yield mode, encode(mode, (viewer, console))
    yield "mixed", encode(console, (viewer, *retired, console))
    yield "broken", b'{"version":1,'
    yield "unknown", encode(viewer, (console,), version=2)
    yield "valid", encode(console, (viewer,))
    yield "reopen", None


def check_settings(session, case, original):
    writable = case in ("valid", "reopen")
    retired = not writable and case not in ("broken", "unknown")

    def check_file():
        require((" settings-warning=" in session.frame()) != writable, "Wrong settings warning")
        if not writable:
            require(session.settings.read_bytes() == original, "Read-only settings changed")

    def blocked():
        frame = session.frame()
        require(" retired=" in frame and " preview=" not in frame, "Retired request was remapped")
        session.enter()
        session.choose("run")
        require(" retired=" in session.frame(),
                "Retired request launched or changed selection")
        check_file()

    def console(trigger):
        session.launch("Console", session.backend,
                       f"origo-hub.exe --backend {session.backend} --console list", trigger)
        session.open_hub()
        check_file()

    check_file()
    require(("retired" in read_tail(session.log, 0).partition("Hub run 1 begin")[0].lower()) == retired,
            "Wrong retirement diagnostic")
    if case in ("broken", "unknown"):
        session.choose("console", session.backend, "list", "favorite")
        console("run")
    else:
        if case == "mixed":
            require(" preview=" in session.frame(), "Legal last request was suppressed")
            for index in (1, 2, 3):
                session.choose(f"favorite.{index}", double=True)
                blocked()
        elif retired:
            blocked()
        elif case == "valid":
            session.choose("favorite")
            console("enter")
        app = session.viewer("raster-fixture", session.backend,
                             "enter" if case == "reopen" else "favorite.0")
        session.finish(app)
        check_file()
        if case == "mixed":
            console("favorite.4")
        elif case == "reopen":
            console("favorite.1")
        if writable:
            saved = json.loads(session.settings.read_bytes())
            require([r["mode"] for r in saved["favorites"]] == ["raster-fixture", "console-list"]
                    and saved["last"] == saved["favorites"][int(case == "reopen")]
                    and saved["otherAdapter"] == "luid:0123456789abcdef",
                    "Viewer/Console settings did not persist")
    session.hub.close()


def deploy(hub, root, *, viewer=True):
    exe = shutil.copy2(hub.resolve(), root)
    folders = ["shaders/DevtoolsOverlay"]
    if viewer:
        folders.append("shaders/SceneShaders")
    if (hub.parent / "D3D12").exists():
        folders.append("D3D12")
    for folder in folders:
        shutil.copytree(hub.parent / folder, root / folder)
    return exe


@contextmanager
def launch_hub(args, root, log, env, case, session_type=Handoff):
    command = [root / args.hub.name, "--backend", args.backend, "--window-diagnostics"]
    with log.open("wb") as output, log.open("rb") as reader, subprocess.Popen(
            command, stdout=output, stderr=subprocess.STDOUT, env=env, cwd=args.output) as child:
        try:
            session = session_type(child, log, reader, root, args.backend)
            yield session
            code = child.wait(timeout=25)
            require(code == int(case == "missing"), f"Unexpected exit {code}, see {log}")
        finally:
            if child.poll() is None:
                child.kill()
    verify_log(log, session.runs, args.strict_validation, root, case)


def validation_env(strict):
    if strict:
        env = layer_environment(layer_settings("sync"))
        env[D3D12_DEBUG_ENV] = "1"
        return env


def shot_backend(args):
    if not args.cross_backend:
        return args.backend
    return "d3d12" if args.backend == "vulkan" else "vulkan"


def run(args, case):
    env = validation_env(args.strict_validation)
    with tempfile.TemporaryDirectory(dir=args.output) as temp:
        # No standalone executables, user settings or current-directory assets.
        root = Path(temp)
        deploy(args.hub, root)
        settings = root / "origo-hub.json"
        if case == "settings":
            for name, original in settings_inputs(args.backend):
                if original is not None:
                    settings.write_bytes(original)
                log = args.output / f"settings-{name}.log"
                with launch_hub(args, root, log, env, name) as session:
                    check_settings(session, name, original)
                if original is not None and name != "valid":
                    require(settings.read_bytes() == original, f"Overwrote {name} settings on exit")
                print(f"Passed settings-{name} ({args.backend}), PID {session.child.pid}, {log}")
            return
        if case == "missing":
            settings.write_bytes(b"{")
        backend = shot_backend(args)
        with launch_hub(args, root, args.output / f"{case}.log", env, case) as session:
            if case == "return":
                session.reenter(backend)
            elif case == "work":
                overviews = check_work(session, backend)
            elif case == "missing":
                check_missing(session, root)
            elif case == "quit":
                session.choose("courtyard", args.backend, "pause")
                session.finish(session.viewer("courtyard", args.backend), quit=True)
        if case == "work":
            standalone = standalone_overview(args, backend, env)
            require(overviews == [standalone, standalone],
                    "Hub and standalone Viewer differ in adapter, view or detailed GPU results")
        print(f"Passed {case} ({args.backend}), PID {session.child.pid}, {session.log}")


def add_options(parser):
    parser.add_argument("--hub", type=Path, required=True)
    parser.add_argument("--backend", choices=("vulkan", "d3d12"), required=True)
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--cross-backend", action="store_true",
                        help="use the other backend for fixed shots, then return to the original")


if __name__ == "__main__":
    cases = ("return", "missing", "quit", "work", "settings")
    parser = argparse.ArgumentParser(description=__doc__)
    add_options(parser)
    parser.add_argument("--strict-validation", action="store_true")
    parser.add_argument("--case", choices=cases, action="append", help="repeat to select cases (default: all)")
    options = parser.parse_args()
    options.output = options.output.resolve()
    options.output.mkdir(parents=True, exist_ok=True)
    for scenario in options.case or cases:
        run(options, scenario)
