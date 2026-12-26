"""Compare quiet and moving-pointer intervals on a non-activating Viewer window."""

import argparse
import json
import math
from pathlib import Path
import statistics
import subprocess
import time

from run_measurement import COURTYARD_SECTIONS, COURTYARD_TRIANGLES, frame_period_ns, uint
from run_window_check import Driver, verify_submission_evidence
from viewer_test_support import (
    artifact_hashes, measurement_environment, outputs_by_scene, require, validation_environment,
    validation_evidence, verify_conditions, verify_device,
)


# Leave several operations around both input transitions out of the distributions.
WARMUP, MEMBERS, GUARD = 20, 120, 16
MOVING = WARMUP + MEMBERS + GUARD
STILL = MOVING + MEMBERS + GUARD
# Viewer retries a busy slot no sooner than 2 ms after the failed check.
SLOT_RETRY_NS = 2_000_000
FRAME_SLOTS = 2
SAMPLE_TIMEOUT_SECONDS = 45
POINTER_INTERVAL_SECONDS = .002
# Stay in the unobstructed part of the paused courtyard viewport.
POINTER_LEFT, POINTER_WIDTH, POINTER_Y = 665, 100, 264


def summarize(rows):
    intervals = sorted(r["hostIntervalNs"] for r in rows)
    return {"operations": [rows[0]["operation"], rows[-1]["operation"]],
            "sequences": [rows[0]["sequence"], rows[-1]["sequence"]], "count": len(rows),
            "medianNs": statistics.median(intervals), "p95Ns": intervals[math.ceil(.95 * len(rows)) - 1],
            "maximumNs": intervals[-1],
            "scenes": sum(bool(r["scenePoint"]) for r in rows),
            "outputs": sum(bool(r["outputPoint"]) for r in rows),
            "busyIntervals": sum(r["frameNotReady"] > 0 for r in rows),
            **{k: sum(r[k] for r in rows) for k in
               ("eventWaits", "eventWaitNs", "frameChecks", "frameNotReady", "presentRetries", "pollCalls")}}


def check(records, fps, vsync=None):
    verify_conditions(records, fps, vsync=vsync)
    device, = [r for r in records if r["event"] == "device"]
    surface, = [r for r in records if r["event"] == "window-conditions"]
    require(surface["generation"] == 1, "expected an uninterrupted first-generation window")
    settled, = [r for r in records if r["event"] == "profile-settlement"]
    rows = [r for r in records if r["event"] == "window-profile"]
    scenes = [r for r in records if r["event"] == "window-publication"]
    outputs = outputs_by_scene(records)
    require(not settled["pending"] and not settled["rejected"] and
            settled["retained"] == len(rows) == len(scenes) >= STILL + MEMBERS
            and rows[0]["hostIntervalNs"] is None, "incomplete or evicted window history")
    workload = {k: scenes[0][k] for k in ("preset", "extent", "worldToView", "verticalFovRadians",
                                         "nearPlaneMeters", "clearColor", "directionalLight", "light",
                                         "animationPhaseSeconds", "rasterDraws", "triangles")}
    require(workload["preset"] == "First World courtyard" and workload["animationPhaseSeconds"] == 0
            and workload["directionalLight"] and workload["rasterDraws"] == COURTYARD_SECTIONS
            and workload["triangles"] == COURTYARD_TRIANGLES, "expected the paused courtyard")
    hz = surface["targetHz"]
    period = frame_period_ns(hz)
    previous_output = 0
    for i, (row, scene) in enumerate(zip(rows, scenes)):
        key = scene["scene"], scene["sequence"]
        output = outputs.pop(key, None)
        require(output is not None, f"missing output association: {key}")
        # This baseline requires uninterrupted presentation. An explicit acquire skip
        # has a scene submission, even though there is no output submission to match.
        if output["event"] == "window-no-output":
            require(output["sceneSubmissionPoint"] == scene["point"] == row["scenePoint"]
                    and output["revision"] == scene["revision"]
                    and output["colorRevision"] == scene["colorRevision"]
                    and not row["outputPoint"], f"incorrect skipped output: {key}")
            raise ValueError(f"acquire skipped at {key}: {output.get('acquireSkip', 'unknown')}")
        require(workload.items() <= scene.items() and not scene["animationPlaying"]
                and scene["geometryWorkStatus"] == "None" and scene["scene"] == scenes[0]["scene"]
                and scene["revision"] == scenes[0]["revision"] == output["sceneRevision"]
                and row["extent"] == scene["extent"] == surface["extent"] == [1000, 780]
                and row["worldToView"] == scene["worldToView"] and row["fov"] == scene["verticalFovRadians"],
                f"changed workload at {i + 1}")
        require(row["scopes"] > 0 and row["counters"] > 0 and not row["sceneTimed"] and not row["outputTimed"],
                f"expected CPU-only recording at {i + 1}")
        # Scene and output share one graphics timeline. Other work may leave gaps.
        scene_point, output_point = uint(row["scenePoint"]), uint(row["outputPoint"])
        require(previous_output < scene_point < output_point,
                f"invalid submission order at {i + 1}: {previous_output}, {scene_point}, {output_point}")
        require(output["event"] == "window-output"
                and row["sequence"] == scene["sequence"] == output["sceneSubmissionSequence"] == i + 1
                and scene_point == uint(scene["point"]) == uint(row["producerPoint"]) == uint(output["sceneSubmissionPoint"])
                and row["colorRevision"] == scene["colorRevision"] == output["colorRevision"]
                and output_point == uint(output["outputSubmissionPoint"])
                and output["presentExport"] and output["status"] == "presented"
                and row["run"] == settled["run"] and row["configuration"] == 1 and not row["pending"],
                f"lost submission at {i + 1}")
        previous_output = output_point
        # In this uninterrupted run each operation submitted an output. Every reuse
        # needs exactly one successful check after any number of unsuccessful checks.
        busy, checks = row["frameNotReady"], row["frameChecks"]
        require((busy == checks == 0 if i < FRAME_SLOTS else busy >= 0 and checks == busy + 1)
                and (checks or not row["frameCheckNs"]), f"missing or extra slot check at {i + 1}")
        if not i:
            continue
        delta = row["hostStartNs"] - rows[i - 1]["hostStartNs"]
        measured = sum(row[k] for k in ("eventWaitNs", "frameCheckNs", "presentRetryNs", "pollNs"))
        require(delta == row["hostIntervalNs"] >= period + busy * SLOT_RETRY_NS
                and 0 <= measured <= delta
                and (row["eventWaits"] or not row["eventWaitNs"]), f"inconsistent operation {i + 1}")
        if not row["frameNotReady"] and not row["presentRetries"]:
            require(row["pollCalls"] == 1, "extra preflight on input wake")
            require(hz or not row["eventWaits"], "unblocked uncapped operation waited")
    require(not outputs, "output without a matching scene")
    # Keep retries in warmup and transition gaps visible without changing the three samples.
    result = {"device": device, "conditions": surface, "workload": workload,
              "checked": len(rows) - 1, "minimumNs": min(r["hostIntervalNs"] for r in rows[1:]),
              "allIntervals": summarize(rows[1:])}
    selected = []
    for name, start in (("before", WARMUP), ("moving", MOVING), ("after", STILL)):
        segment = rows[start:start + MEMBERS]
        selected.extend(segment)
        sample = summarize(segment)
        require(sample["count"] == sample["scenes"] == sample["outputs"] == MEMBERS,
                f"incomplete submission coverage in {name}")
        result[name] = sample
    # Take one percentile over all fixed members, excluding the transition guards.
    result["sample"] = summarize(selected)
    return result


def verify_reference(result, reference):
    # Pacing and presentation are experimental variables, not workload identity.
    for key in ("device", "sha256", "workload"):
        require(result[key] == reference.get(key), f"pacing reference mismatch: {key}")
    for name in ("before", "moving", "after"):
        require(result[name]["sequences"] == reference[name]["sequences"],
                f"pacing reference uses a different {name} sample")


def run(args, *, capture=False, panel=False, validate=False):
    output = args.output.resolve()
    output.mkdir(parents=True, exist_ok=False)
    viewer = args.viewer.resolve()
    command = [str(viewer), "--backend", args.backend, "--adapter", args.adapter, "--window-diagnostics",
               "--courtyard", "--animation-time", "0", "--profile-window", "cpu"]
    if args.window_fps:
        command.extend(("--window-fps", args.window_fps))
    if args.vsync is not None:
        command.extend(("--vsync", args.vsync))
    if capture:
        command.append("--capture-submissions")
    require(not panel or capture, "panel requires submission evidence")
    env = validation_environment(args.backend, True) if validate else measurement_environment()
    log = output / "native.log"
    moves = []
    with log.open("wb") as writer, log.open("rb") as stream:
        child = subprocess.Popen(command, cwd=output, env=env,
                                 stdout=writer, stderr=subprocess.STDOUT)
        try:
            driver = Driver(child, stream, False)
            driver.wait("Viewer", driver.window.find)
            driver.wait("first output", lambda: driver.event("window-output"))
            require(not driver.window.is_foreground(), "diagnostic window took focus")
            if panel:
                driver.wait_frames(0, "initial overlay")
                start = driver.click("Investigate", separate_edges=True)
                opened = driver.wait("visible investigation", lambda: driver.event("investigation", start))
                require(opened["current"] <= WARMUP, "panel opened after warmup")
            deadline = time.monotonic() + SAMPLE_TIMEOUT_SECONDS
            while True:
                driver.collect()
                latest = next(r["sceneSubmissionSequence"] for r in reversed(driver.records)
                              if r["event"] == "window-output")
                if latest >= STILL + MEMBERS:
                    break
                require(child.poll() is None and time.monotonic() < deadline, "sampling stalled")
                if WARMUP + MEMBERS <= latest < MOVING + MEMBERS + GUARD // 2:
                    x, y = POINTER_LEFT + len(moves) % POINTER_WIDTH, POINTER_Y
                    moves.append([latest, time.perf_counter_ns(), x, y])
                    driver.window.move_pointer(x, y)
                time.sleep(POINTER_INTERVAL_SECONDS)
            driver.finish()
        finally:
            if child.poll() is None:
                child.kill()
                child.wait()
    require(moves and moves[0][0] < MOVING and moves[-1][0] >= MOVING + MEMBERS,
            "pointer traffic did not span the moving sample")
    result = check(driver.records, args.window_fps, args.vsync)
    if validate:
        result["validation"] = validation_evidence(
            log.read_text(encoding="utf-8", errors="replace"), args.backend, True)
    if capture:
        verify_submission_evidence(driver.records)
    require(any(r["event"] == "submission-evidence" for r in driver.records) == capture,
            "wrong Capture mode")
    panels = [r for r in driver.records if r["event"] == "investigation"]
    require(bool(panels) == panel and not any(r["hide"] for r in panels), "unexpected panel state")
    result["panelReports"] = len(panels)
    verify_device(result["device"], args.backend, args.adapter)
    result.update(command=command, sha256=artifact_hashes(viewer, overlay=True), moves=moves)
    if args.reference:
        verify_reference(result, json.loads(args.reference.read_bytes()))
    (output / "summary.json").write_text(json.dumps(result, indent=2), encoding="utf-8")
    print(args.backend, args.window_fps or "default", result["conditions"]["presentMode"],
          result["checked"], "intervals verified,",
          len(moves), "pointer messages posted")
    return result


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--viewer", required=True, type=Path)
    parser.add_argument("--backend", required=True, choices=("vulkan", "d3d12"))
    parser.add_argument("--adapter", required=True)
    parser.add_argument("--output", required=True, type=Path)
    parser.add_argument("--reference", type=Path, help="match the deployment and workload of a pacing summary.json")
    parser.add_argument("--window-fps", choices=("30", "60", "uncapped"))
    parser.add_argument("--vsync", choices=("on", "off"))
    parser.add_argument("--capture-submissions", action="store_true")
    parser.add_argument("--panel", action="store_true", help="open the investigation during warmup")
    parser.add_argument("--validate", action="store_true", help="strict preflight, never use its timings")
    options = parser.parse_args()
    run(options, capture=options.capture_submissions or options.panel,
        panel=options.panel, validate=options.validate)
