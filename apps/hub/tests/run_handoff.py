"""Exercise in-process window handoff on an interactive Windows desktop."""

import argparse
import json
import ctypes as c
from ctypes import wintypes as w
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile
import time

ROOT = Path(__file__).resolve().parents[3]
sys.path.insert(0, str(ROOT / "apps/sandbox/tests"))
sys.path.insert(0, str(ROOT / "apps/viewer/tests"))
sys.path.insert(0, str(ROOT))
from win32_sandbox_window import SandboxWindow, bind, check
from courtyard_reference import verify_courtyard_data
from run_courtyard_capture import VIEW_FIELDS, adapter_id, verify_view
from run_window_check import Driver
from viewer_test_support import PREFIX, validation_evidence, verify_work
from tools.d3d12_diagnostics import D3D12_DEBUG_ENV, d3d12_evidence
from tools.vulkan_layers import check_layers, layer_environment, layer_settings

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


def work_arguments(backend):
    return ["--backend", backend, "--courtyard-shot", "overview",
            "--geometry-work", "detailed:auto", "--window-diagnostics"]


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


def standalone_overview(args, env):
    viewer = args.hub.with_name("origo-viewer.exe").resolve()
    log = args.output / "work-cli.log"
    with log.open("wb") as stream, log.open("rb") as reader, subprocess.Popen(
            [viewer, *work_arguments(args.backend)], stdout=stream, stderr=subprocess.STDOUT,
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
                        args.backend, args.strict_validation)
    return verify_overview(driver.records, args.backend)


def verify_log(text, case, backend, strict, cross, root):
    apps = ["Hub", "Viewer"]
    if case != "quit":
        apps.extend(("Hub", "Viewer" if case == "work" else "Sandbox", "Hub"))
    if case == "return":
        apps.extend(("Sandbox", "Hub"))
    if cross and case == "return":
        apps.extend(("Viewer", "Hub"))
        target = "D3D12" if backend == "vulkan" else "Vulkan"
        require(text.count(f"end Viewer exit=0 threadQuit=0 cleanupFailed=0 backend={target}") == 2,
                "Expected two Viewer runs on the opposite backend")
        require(text.count("--courtyard-shot reverse-edited") == 2, "Lost the favorite camera")
    expected = []
    for number, app in enumerate(apps, 1):
        expected.append((str(number), "begin", app))
        if case != "missing" or number != 5:
            expected.append((str(number), "end", app))
    events = re.findall(r"^Hub run (\d+) (begin|end) (\w+)", text, re.M)
    require(events == expected, f"Unexpected handoff order: {events}")
    overviews = []
    for number, app in enumerate(apps, 1):
        run, _, result = text.split(f"Hub run {number} begin {app}", 1)[1].partition(
            f"Hub run {number} end {app}")
        if case == "missing" and app == "Viewer":
            require("cannot open required scene shader" in run and "Geometry.orsc" in run,
                    "Viewer did not report the missing scene shader")
        else:
            require(re.search(r"Released swapchain generation \d+: shutdown", run),
                    f"Missing swapchain shutdown in run {number}")
        if case == "work" and app == "Viewer":
            name = "D3D12" if backend == "d3d12" else "Vulkan"
            require(result.startswith(f" exit=0 threadQuit=0 cleanupFailed=0 backend={name} "),
                    f"Viewer run {number} failed or used the wrong backend")
            command = "Hub launch origo-viewer.exe " + " ".join(work_arguments(backend))
            require(command in run.splitlines(), f"Wrong fixed-shot argv in run {number}")
            records = [json.loads(line[len(PREFIX):]) for line in run.splitlines()
                       if line.startswith(PREFIX)]
            overviews.append(verify_overview(records, backend))
        if app == "Hub" and backend == "d3d12":
            verify_runtime(run, root)
        if app == "Hub" and not (case == "missing" and number == 5):
            name = "D3D12" if backend == "d3d12" else "Vulkan"
            require(f"Origo Hub | {name} |" in run,
                    "Wrong Hub backend")
        if strict:
            d3d12 = backend == "d3d12" if app == "Hub" else "backend=D3D12" in result.splitlines()[0]
            if d3d12:
                evidence = d3d12_evidence(run, allowed_warnings=())
                require(evidence["status"] == "passed", str(evidence))
            else:
                check_layers(run, "sync")
    if case == "missing":
        require("Origo Hub (shader):" in text and "Hub closed" not in text, "Hub rebuild did not fail")
    else:
        require("Hub closed" in text, "Missing normal shutdown")
    require(f"end Viewer exit={int(case == 'missing')} threadQuit={int(case == 'quit')} cleanupFailed=0"
            in text, "Unexpected Viewer result")
    if case != "quit":
        require(text.count("end Sandbox exit=0 threadQuit=0 cleanupFailed=0") == apps.count("Sandbox"),
                "Unexpected Sandbox result")
    return overviews


def click_control(window, log, name, wait=None, *, double=False):
    # Only use complete frames from the current Hub window at its current client extent.
    text = log.read_text(errors="replace")
    width, height = window.client_extent()
    frames = [line for line in text.rsplit(" begin Hub\n", 1)[-1].split("\n")[:-1]
              if line.startswith("Frame ") and f" extent {width}x{height} passes 2 " in line]
    require(frames, f"No presented Hub controls at {width}x{height}")
    rect = re.search(rf" {re.escape(name)}=(-?\d+),(-?\d+),(-?\d+),(-?\d+)\b", frames[-1])
    require(rect, f"Missing Hub control {name} in {frames[-1]}")
    x0, y0, x1, y1 = map(int, rect.groups())
    require(0 <= x0 < x1 <= width and 0 <= y0 < y1 <= height, f"Clipped {name}: {rect.group()}")
    for _ in range(2 if double else 1):
        window.click((x0 + x1) // 2, (y0 + y1) // 2)
    if wait:
        # Allow both button edges and the next popup layout to reach ImGui.
        count = text.count("passes 2")
        wait(lambda current: current.count("passes 2") >= count + 5, name)


def drive(child, log, case, root, cross, backend):
    previous = None
    thread = None

    def wait(predicate, label):
        end = time.monotonic() + 25
        while not predicate(log.read_text(errors="replace")):
            if child.poll() is not None or time.monotonic() >= end:
                raise RuntimeError(f"Waiting for {label}, exit={child.poll()}, see {log}")
            time.sleep(0.05)

    def window(number, app, marker):
        nonlocal previous, thread
        current = SandboxWindow(child.pid, f"Origo{app}Window")
        start = f"Hub run {number} begin {app}"
        wait(lambda text: marker in text.partition(start)[2] and current.find(), start)
        require(not previous or not is_window(previous), "Previous window survived the handoff")
        previous = current._handle()
        owner = current._owner(previous, None)
        require(owner and (not thread or owner == thread), "Changed UI thread")
        thread = owner
        return current

    def placement(current):
        rect = w.RECT()
        check(current._outer_rect(current._handle(), c.byref(rect)), "GetWindowRect")
        return rect.left, rect.top, current.client_extent()

    hub = window(1, "Hub", "passes 2")
    hub.resize(808, 580)
    wait(lambda text: "extent 808x580 passes 2" in text, "resized Hub")
    saved = placement(hub)
    if case == "work":
        for name in ("fixed-shot", backend, "work-detailed", "favorite"):
            click_control(hub, log, name, wait)
        click_control(hub, log, "run")
        window(2, "Viewer", '"status":"presented"').close()
        hub = window(3, "Hub", "passes 2")
        require(placement(hub) == saved, "Hub placement changed after Detailed Viewer")
        setup = json.loads((root / "origo-hub.json").read_text(encoding="utf-8"))
        require(setup["last"] == setup["favorites"][0] and setup["last"]["mode"] == "overview"
                and setup["last"]["geometryWork"] == "detailed"
                and "workCapacity" not in setup["last"], "Detailed favorite not saved")
        click_control(hub, log, "work-none", wait)
        click_control(hub, log, "favorite.0", double=True)
        window(4, "Viewer", '"status":"presented"').close()
        hub = window(5, "Hub", "passes 2")
        require(placement(hub) == saved, "Hub placement changed after Detailed relaunch")
        hub.close()
        return
    if cross and case == "return":
        # Launch a camera on the opposite backend and save the setup for a later double-click.
        for name in ("fixed-shot", cross, "camera", "reverse-edited", "favorite"):
            click_control(hub, log, name, wait)
    click_control(hub, log, "run")
    if case != "missing":
        viewer = window(2, "Viewer", '"status":"presented"')
        if cross and case == "return":
            saved_request = json.loads((root / "origo-hub.json").read_text())
            require(saved_request["last"] == saved_request["favorites"][0]
                    and saved_request["last"]["mode"] == "reverse-edited"
                    and saved_request["last"]["backend"].lower() == cross, "Setup not saved before entry")
        if case == "quit":
            check(post_thread(thread, 0x0012, 0, 0), "PostThreadMessageW (WM_QUIT)")
            return
        viewer.close()
    hub = window(3, "Hub", "passes 2")
    require(placement(hub) == saved, "Hub placement changed after Viewer")
    if case == "missing":
        current = log.read_text(errors="replace").partition("Hub run 3 begin Hub")[2]
        require(any(" run-failure=" in line and " settings-warning=" in line
                    for line in current.splitlines()), "Settings warning obscured the Viewer failure")
        require((root / "origo-hub.json").read_text(encoding="utf-8") == "{",
                "Hub replaced unreadable preferences")
    if cross and case == "return":
        click_control(hub, log, "vulkan" if cross == "d3d12" else "d3d12", wait)
    click_control(hub, log, "clear", wait)
    click_control(hub, log, "run")
    sandbox = window(4, "Sandbox", "Swapchain generation 1:")
    sandbox.resize(700, 420)
    wait(lambda text: "Swapchain generation 2: 700x420" in text, "resized Sandbox")
    if case == "missing":
        # Only the temporary deployment is modified. The next Hub must stop on failure.
        overlay = root / "shaders/DevtoolsOverlay/ImGui.orsc"
        overlay.rename(overlay.with_suffix(".missing"))
    sandbox.close()
    if case != "missing":
        hub = window(5, "Hub", "passes 2")
        require(placement(hub) == saved, "Hub placement changed after Sandbox")
        # A held key from the previous window cannot start a second run. A fresh Enter can.
        def enter(repeat):
            hwnd = hub._handle()
            check(hub._post(hwnd, 0x0100, 0x0D, 0x40000001 if repeat else 1), "WM_KEYDOWN")
            check(hub._post(hwnd, 0x0101, 0x0D, 0xC0000001), "WM_KEYUP")

        frames = log.read_text(errors="replace").count("passes 2")
        enter(True)
        wait(lambda text: text.count("passes 2") >= frames + 5,
             "Hub frames after held Enter")
        enter(False)
        window(6, "Sandbox", "Swapchain generation 1:").close()
        hub = window(7, "Hub", "passes 2")
        if cross:
            click_control(hub, log, "favorite.0", double=True)
            window(8, "Viewer", '"status":"presented"').close()
            hub = window(9, "Hub", "passes 2")
        hub.close()


def run(args, case):
    cross = ("d3d12" if args.backend == "vulkan" else "vulkan") if args.cross_backend else None
    source = args.hub.parent
    log = args.output / f"{case}.log"
    env = None
    if args.strict_validation:
        env = layer_environment(layer_settings("sync"))
        env[D3D12_DEBUG_ENV] = "1"
    with tempfile.TemporaryDirectory(dir=args.output) as temp:
        # The Hub must work with no standalone executables and a different working directory.
        root = Path(temp)
        exe = shutil.copy2(args.hub, root)
        if (source / "D3D12").exists():
            shutil.copytree(source / "D3D12", root / "D3D12")
        ignore = shutil.ignore_patterns("Geometry.orsc") if case == "missing" else None
        shutil.copytree(source / "shaders", root / "shaders", ignore=ignore)
        if case == "missing":
            # A persistent preferences warning must coexist with the Viewer error.
            (root / "origo-hub.json").write_text("{", encoding="utf-8")
        command = [exe, "--backend", args.backend, "--window-diagnostics"]
        with log.open("wb") as stream, subprocess.Popen(
                command, stdout=stream, stderr=subprocess.STDOUT, env=env, cwd=args.output) as child:
            try:
                drive(child, log, case, root, cross, args.backend)
                code = child.wait(timeout=25)
                require(code == int(case == "missing"), f"Unexpected exit {code}, see {log}")
            finally:
                if child.poll() is None:
                    child.kill()
        overviews = verify_log(log.read_text(encoding="utf-8", errors="replace"), case,
                               args.backend, args.strict_validation, cross, root)
        if case == "work":
            standalone = standalone_overview(args, env)
            require(overviews == [standalone, standalone],
                    "Hub and standalone Viewer differ in adapter, view or detailed GPU results")
        print(f"Passed {case} ({args.backend}), PID {child.pid}, {log}")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--hub", type=Path, required=True)
    parser.add_argument("--backend", choices=("vulkan", "d3d12"), required=True)
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--strict-validation", action="store_true")
    parser.add_argument("--cross-backend", action="store_true",
                        help="also run a fixed camera and a favorite on the other backend")
    options = parser.parse_args()
    options.output = options.output.resolve()
    options.output.mkdir(parents=True, exist_ok=True)
    for scenario in ("return", "missing", "quit", "work"):
        run(options, scenario)
