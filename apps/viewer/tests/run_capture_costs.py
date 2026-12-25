"""Run an isolated Viewer comparison with fixed work, explicit device and fresh processes."""

import argparse
import hashlib
import json
import math
from pathlib import Path
import subprocess
import time
from types import SimpleNamespace

from capture_pairs import compare, order
from run_courtyard_benchmark import run_once
from viewer_test_support import (
    PREFIX, artifact_hashes, measurement_environment, require, validation_environment,
    validation_evidence, verify_device,
)

# Calibration repeats the normal use of the same binary on both sides.
MODES = {
    "offscreen": ("removed", "off"),
    "window": ("removed", "off"),
    "index": ("off", "index"),
    "panel": ("index", "panel"),
    "graph": ("base", "graph"),
    "copy": ("graph", "copy"),
    "once": ("base", "once"),
}
WINDOW = {"window", "index", "panel"}
SCENE = {"graph", "copy", "once"}
WARMUP, FRAMES = 120, 900


def save(path, data):
    with path.open("x", encoding="utf-8") as stream:
        json.dump(data, stream, indent=2, allow_nan=False)


def executable(args, mode):
    tree = args.removed if mode == "removed" else args.build
    name = "origo-viewer-work-tests.exe" if args.case in SCENE else "origo-viewer.exe"
    return tree.resolve() / args.config / name


def settings(tree):
    lines = (tree / "CMakeCache.txt").read_text(encoding="utf-8").splitlines()
    keys = {"CMAKE_CXX_COMPILER", "CMAKE_GENERATOR", "CMAKE_HOME_DIRECTORY"}
    values = {}
    for line in lines:
        key, _, setting = line.partition(":")
        if (key.startswith("ORIGO_") and setting.startswith("BOOL=")
                or key.startswith("CMAKE_") and "_FLAGS" in key or key in keys):
            values[key] = setting.split("=", 1)[1]
    return values


def deployment(args):
    viewer = executable(args, "off")
    inputs = artifact_hashes(viewer, args.case in WINDOW, detailed=True)
    config = settings(args.build)
    capture = ("ORIGO_BUILD_CAPTURE", "ORIGO_BUILD_CAPTURE_IO")
    require(all(config[k] == "ON" for k in capture), "expected both Capture options")
    if "removed" in MODES[args.case]:
        require(args.removed is not None, "provide a matching --removed build")
        require(settings(args.removed) == dict(config, **dict.fromkeys(capture, "OFF")),
                "unmatched build settings")
        other = artifact_hashes(executable(args, "removed"), args.case in WINDOW, detailed=True)
        removed = other.pop(viewer.name)
        require(removed != inputs[viewer.name] and all(inputs[k] == value for k, value in other.items()),
                "identical binaries or mismatched shaders")
        inputs["removed"] = removed
    return dict(files=inputs, settings=config)


# Fixed Detailed workload: ordinary intra-graph barriers and the final GPU uses
# left on each buffer (compute write, optional shader read, and readback copy).
BUFFER_USES = {
    "Fixed geometry work": (2, "CW"),
    "Compact work": (3, "CRW"),
    "Work counts": (3, "CRW"),
    "Work diagnostics": (3, "CW"),
    "Work bucket": (2, "CRW"),
    "Work checks": (2, "CW"),
}
# Color and depth transitions plus six host readbacks. Initial uploads add
# dependencies only on the first warm-up submission.
OTHER_BARRIERS = 3 + len(BUFFER_USES)
INITIAL_BARRIERS = 19
FULL_REUSE_BARRIERS = OTHER_BARRIERS + sum(local + len(uses) for local, uses in BUFFER_USES.values())
TRACE = "Scene barriers "


def check_scene_barriers(trace, copying):
    require(len(trace) == WARMUP + FRAMES, "incomplete scene barrier history")
    previous = {}
    measured = 0
    observations = 4 if copying else 0  # Before and after each of the two copies.
    for sequence, line in enumerate(trace, 1):
        header, *buffers = line.split("|")
        index, total, captured = map(int, header.split())
        require(index == sequence and captured == observations, f"wrong scene barrier header {sequence}")
        expected = INITIAL_BARRIERS if sequence == 1 else OTHER_BARRIERS
        current = {}
        names = set()
        for item in buffers:
            name, identity, count, sources = item.split(":")
            allocation = int(identity)
            require(name in BUFFER_USES and name not in names and 0 < allocation < 2**64
                    and allocation not in current, f"invalid buffer identity at scene {sequence}")
            names.add(name)
            local, final = BUFFER_USES[name]
            # Use the prior role of this allocation, even after a gap or a role change.
            prior = previous.get(allocation, "")
            needed = local + len(prior) + (observations if name == "Work counts" else 0)
            require("".join(sorted(sources)) == prior and int(count) == needed,
                    f"scene {sequence} {name} allocation {allocation}: expected {needed} barriers "
                    f"with sources {prior!r}, got {count} with {sources!r}")
            current[allocation] = final
            expected += needed
        require(names == BUFFER_USES.keys() and total == expected, f"wrong barrier set at scene {sequence}")
        previous.update(current)
        if sequence > WARMUP:
            measured += expected
    return measured


def scene_result(text, backend, adapter, mode, check):
    device, = (json.loads(line[len(PREFIX):]) for line in text.splitlines() if line.startswith(PREFIX))
    require(device["event"] == "device", "missing device")
    verify_device(device, backend, adapter)
    row, = (line for line in text.splitlines() if line.startswith("Scene cost "))
    n, t1, t2, t3, delivered, copies, dispatches, barriers, capture, resources, reuses = map(
        int, row.split()[2:])
    graphs = {"base": 0, "graph": FRAMES, "copy": FRAMES, "once": 1}[mode]
    expected = {"base": 0, "graph": 0, "copy": 2 * FRAMES, "once": 2}[mode]
    require(n == delivered == FRAMES and copies == expected and 0 < t1 <= t2 <= t3,
            "missing deliveries, wrong copy count or invalid boundaries")
    trace = [line[len(TRACE):] for line in text.splitlines() if line.startswith(TRACE)]
    if check and mode in ("graph", "copy"):
        expected_barriers = check_scene_barriers(trace, mode == "copy")
    else:
        require(not trace, "unexpected continuous scene traversal")
        # The single observation has no recorded history. Retain its full reuse check.
        expected_barriers = FULL_REUSE_BARRIERS + 2 * copies if check and mode == "once" else 0
    counts = (dispatches, barriers, capture, resources)
    require(counts == ((7 * graphs, expected_barriers, 2 * copies, 20 * graphs)
                       if check else (0, 0, 0, 0)), "unexpected scene commands or barriers")
    return dict(workload=[device, n, delivered], metricNs=t2 / n, submittedNs=t1, completedNs=t2,
                collectedNs=t3, copies=copies, counts=counts if check else None, reuseWaits=reuses)


def scene(args, mode, path):
    exe = executable(args, mode)
    check = args.phase == "check"
    command = [str(exe), args.backend, str(exe.parent / "shaders/SceneShaders"),
               "--check-cost" if check else "--cost", mode, "--adapter", args.adapter]
    env = validation_environment(args.backend, True) if check else measurement_environment()
    log = path.with_suffix(".log")
    diagnostics = path.with_suffix(".stderr")
    with log.open("xb") as stream, diagnostics.open("xb") as errors:
        subprocess.run(command, stdout=stream, stderr=errors, env=env, check=True, timeout=180)
    text = "\n".join(p.read_text(encoding="utf-8", errors="replace") for p in (log, diagnostics))
    if check:
        validation_evidence(text, args.backend, True)
    else:
        require(not any(key in text for key in ("ORIGO_D3D12_VALIDATION", "VUID-", "SYNC-HAZARD")),
                "unexpected validation output")
    return dict(command=command, **scene_result(text, args.backend, args.adapter, mode, check))


def offscreen(args, mode, path):
    spec = SimpleNamespace(backend=args.backend, adapter=args.adapter, validate=args.phase == "check",
                           shot="overview", geometry_work="detailed:auto", height=1080,
                           frames=FRAMES, warmup=WARMUP)
    command = [str(executable(args, mode)), "--backend", args.backend, "--adapter", args.adapter,
               "--courtyard-shot", spec.shot, "--geometry-work", spec.geometry_work,
               "--benchmark-offscreen", str(WARMUP), str(FRAMES), str(spec.height)]
    device, batch = run_once(command, spec, path.with_suffix(".log"))
    require(device["configuration"] == args.config, "wrong configuration")
    dynamic = {"submittedNs", "completedNs", "collectedNs", "reuseWaits", "validation"}
    fixed = {k: v for k, v in batch.items() if k not in dynamic}
    return dict(workload=[device, fixed], command=command, batch=batch, metricNs=batch["completedNs"] / FRAMES)


def window(args, mode, path):
    import run_frame_pacing as pacing

    spec = SimpleNamespace(viewer=executable(args, mode), backend=args.backend, adapter=args.adapter,
                           output=path, window_fps="60", vsync="on", reference=None)
    result = pacing.run(spec, capture=mode in ("index", "panel"), panel=mode == "panel",
                        validate=args.phase == "check")
    require(result["device"]["configuration"] == args.config and result["conditions"]["presentMode"] == "fifo",
            "wrong window configuration")
    fixed = [result[k] for k in ("device", "conditions", "workload")]
    fixed.extend(result[k]["sequences"] for k in ("before", "moving", "after"))
    return dict(workload=fixed, metricNs=result["sample"]["p95Ns"], sample=result["sample"],
                allIntervals=result["allIntervals"], panelReports=result["panelReports"])


def run(args):
    require(args.phase == "check" or (args.blocks is not None and args.blocks >= 2
            and args.limit is not None and math.isfinite(args.limit) and args.limit > 0),
            "declare --blocks and a positive --limit before timing")
    args.output.mkdir(parents=True)
    modes = MODES[args.case]
    if args.phase == "calibrate":
        control = "off" if modes[0] == "removed" else modes[0]
        modes = (control, control)
    sequence = ["AB"] if args.phase == "check" else [order(i) for i in range(args.blocks)]
    plan = dict(case=args.case, phase=args.phase, config=args.config, modes=modes, sequence=sequence,
                backend=args.backend, adapter=args.adapter, deployment=deployment(args),
                metric="P95 interval ns" if args.case in WINDOW else "completion ns per scene",
                limit=args.limit, limitUnit="ns" if args.case in WINDOW else "percent",
                script=hashlib.sha256(Path(__file__).read_bytes()).hexdigest())
    save(args.output / "plan.json", plan)
    invoke = window if args.case in WINDOW else scene if args.case in SCENE else offscreen
    rows = []
    for index, side in enumerate("".join(sequence)):
        mode = modes[side == "B"]
        row = invoke(args, mode, args.output / f"{index:03}-{side}")
        row.update(index=index, side=side, mode=mode, finish=time.time())
        save(args.output / f"{index:03}.json", row)
        require(not rows or rows[0]["workload"] == row["workload"], "workload or device changed")
        rows.append(row)
        if len(rows) % 4 == 0:
            print(args.case, args.phase, len(rows) // 4, [round(r["metricNs"]) for r in rows[-4:]], flush=True)
    require(deployment(args) == plan["deployment"], "deployment changed")
    if args.phase != "check":
        result = compare(rows, "metricNs", args.blocks)
        save(args.output / "result.json", result)
        print(result["delta" if args.case in WINDOW else "percent"])


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--case", choices=MODES, required=True)
    parser.add_argument("--phase", choices=("check", "calibrate", "measure"), required=True)
    parser.add_argument("--backend", choices=("vulkan", "d3d12"), required=True)
    parser.add_argument("--adapter", required=True)
    parser.add_argument("--build", type=Path, required=True)
    parser.add_argument("--removed", type=Path)
    parser.add_argument("--config", choices=("Develop", "Release"), default="Develop")
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--blocks", type=int)
    parser.add_argument("--limit", type=float, help="P95 increase in ns for windows, percent otherwise")
    run(parser.parse_args())
