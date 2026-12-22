"""Measure the incremental cost of the two profiler layouts on one Windows adapter."""

import argparse
import hashlib
import json
import math
from pathlib import Path
import random
import statistics
import subprocess
import time

from run_measurement import WINDOW_CONDITIONS, frame_period_ns
from viewer_test_support import (
    PREFIX, artifact_hashes, expected_conditions, measurement_environment, require, verify_device,
)

MODES = {"H": "hidden", "C": "compact", "E": "expanded"}
WARMUP, MEMBERS = 120, 300
HELD_INDEX = WARMUP // 2 - 1
EXTENT = [1000, 780]
TOOL_MARGIN = 12
EXPANDED_HEIGHT_FRACTION = .45
TOOL_HEIGHT = EXTENT[1] - 2 * TOOL_MARGIN - math.floor(EXTENT[1] * EXPANDED_HEIGHT_FRACTION)
# Two directions in each independent block, with the order reversed on alternate blocks.
BLOCKS = ("HCEECH", "ECHHCE")
CALIBRATION = "HH" * 5
SEED = 41791


def digest(value):
    return hashlib.sha256(json.dumps(value, sort_keys=True, separators=(",", ":")).encode()).hexdigest()


def rank(values, fraction):
    return sorted(values)[math.ceil(len(values) * fraction) - 1]


def stats(values):
    return {"count": len(values), "p50": rank(values, .50), "p95": rank(values, .95),
            "max": max(values), "mean": statistics.mean(values)}


def compare(blocks, a, b):
    def delta(left, right):
        return {"ns": right - left, "percent": 100 * (right - left) / left if left else None}

    pairs = []
    reference = blocks[0][0]["header"]
    fields = WINDOW_CONDITIONS | {"extent"}
    for block in blocks:
        pair = [r for r in block if r["mode"] in (a, b)]
        require(all(key in reference and key in run["header"] and run["header"][key] == reference[key]
                    for run in pair for key in fields),
                "cannot pair different window conditions")
        for x, y in zip(pair[::2], pair[1::2]):
            first = x["mode"] == a
            left, right = (x, y) if first else (y, x)
            change = {k: delta(v["p50"], right["metrics"][k]["p50"])
                      for k, v in left["metrics"].items() if k.endswith("Ns")}
            pairs.append({"order": "AB" if first else "BA", "delta": change})
    result = {}
    for key in pairs[0]["delta"]:
        differences = [p["delta"][key]["ns"] for p in pairs]
        summary = {"median": statistics.median(differences)}
        if a == b:
            summary["absoluteMedian"] = statistics.median(map(abs, differences))
        else:
            for direction in ("AB", "BA"):
                summary[direction] = statistics.median(
                    p["delta"][key]["ns"] for p in pairs if p["order"] == direction)
            rng = random.Random(SEED)
            units = list(zip(differences[::2], differences[1::2]))
            medians = [statistics.median(v for pair in rng.choices(units, k=len(units)) for v in pair)
                       for _ in range(2000)]
            summary["blockInterval95"] = [rank(medians, p) for p in (.025, .975)]
        result[key] = summary
    return {"pairs": pairs, "effects": result}


def read_run(path, mode, conditions):
    events = [json.loads(line[len(PREFIX):]) for line in path.read_text(encoding="utf-8").splitlines()
              if line.startswith(PREFIX)]
    device, header, *rows, done = events
    require(device["event"] == "device" and header["event"] == "display-measurement"
            and done["status"] == "passed" and header["mode"] == MODES[mode], "wrong run")
    require(len(rows) == header["peakSamples"] == WARMUP + MEMBERS and header["members"] == MEMBERS
            and header["warmup"] == WARMUP and header["held"] == rows[HELD_INDEX]["operation"]
            and header["toolHeight"] == TOOL_HEIGHT, "changed measurement/selection")
    require(conditions.items() <= header.items() and header["extent"] == EXTENT
            and header["generation"] == 1, f"changed display conditions in {path}")
    period = frame_period_ns(conditions["targetHz"])
    inputs = []
    samples = []
    previous = rows[WARMUP - 1]
    for n, row in enumerate(rows[WARMUP:], WARMUP + 1):
        scene, output, cost = row["scene"], row["output"], row["cost"]
        require(row["valid"] and row["presented"] and not row["retained"]
                and row["extent"] == EXTENT and n == row["sequence"] == row["step"]
                and row["configuration"] == 1 and 0 < row["color"] == row["import"]
                and row["draws"] == 25 and row["uploads"] == 0
                and row["startNs"] - previous["startNs"] == row["intervalNs"] >= period
                and (row["eventWaits"] or not row["eventWaitNs"])
                and 0 <= row["eventWaitNs"] <= row["intervalNs"]
                and "ns" in scene and "ns" in output and scene["point"] == row["producer"]
                and output["point"] == scene["point"] + 1
                and len(scene["passes"]) == 1 and len(output["passes"]) == 2,
                f"wrong path or missing timing at {n} in {path}")
        previous = row
        # Color revisions belong to individual pooled textures. Check the import above
        # and compare the publication and commands across independently scheduled runs.
        signature = {k: row[k] for k in ("camera", "extent", "fov", "revision", "draws",
                                          "triangles", "uploads", "sequence", "producer")}
        signature["passes"] = [p[0] for p in scene["passes"] + output["passes"]]
        signature["commands"] = {k: v for k, v in cost.items() if k not in ("uiNs", "output.draws")}
        inputs.append(signature)
        samples.append({"uiNs": cost["uiNs"], "sceneNs": scene["ns"], "outputNs": output["ns"],
                        "overlayNs": output["passes"][1][1], "draws": cost["output.draws"],
                        "vertices": row["vertices"], "indices": row["indices"],
                        "intervalNs": row["intervalNs"], "eventWaitNs": row["eventWaitNs"],
                        "eventWaits": row["eventWaits"],
                        "deliveryNs": row["deliveryNs"], "ageNs": output["ageNs"],
                        "sceneAgeNs": scene["ageNs"], "ageSteps": output["ageSteps"]})
    return {"mode": mode, "file": path.name, "header": header, "device": device,
            "business": digest(inputs), "metrics": {k: stats([s[k] for s in samples]) for k in samples[0]}}


def run(args):
    root = args.output.resolve()
    root.mkdir(parents=True, exist_ok=False)
    viewer = args.viewer.resolve()
    env = measurement_environment()
    conditions = expected_conditions(args.window_fps, args.vsync)
    plan = {**conditions, "backend": args.backend, "adapter": args.adapter,
            "viewer": artifact_hashes(viewer, overlay=True),
            "validation": "off", "seed": SEED, "pilot": CALIBRATION, "blocks": BLOCKS,
            "warmup": WARMUP, "members": MEMBERS, "input": "paused courtyard, no interaction",
            "statistic": "median paired delta of per-run nearest-rank p50, 2000 block resamples",
            "decision": "descriptive only; require complete matched coverage, no outlier removal"}
    (root / "plan.json").write_text(json.dumps(plan, indent=2), encoding="utf-8")
    # Allow for the requested pacing in addition to startup, rendering and shutdown.
    hz = conditions["targetHz"]
    timeout = 60 + ((plan["warmup"] + plan["members"]) / hz if hz else 0)
    runs = []
    groups = []
    for order in (CALIBRATION, *BLOCKS):
        group = []
        for mode in order:
            path = root / f"{len(runs):02d}-{mode}.log"
            command = [viewer, "--backend", args.backend, "--adapter", args.adapter,
                       "--measure-display", MODES[mode]]
            if args.window_fps is not None:
                command.extend(("--window-fps", args.window_fps))
            if args.vsync is not None:
                command.extend(("--vsync", args.vsync))
            start = time.monotonic()
            with path.open("wb") as log:
                subprocess.run(command, env=env, cwd=root, stdout=log, stderr=subprocess.STDOUT,
                               timeout=timeout, check=True)
            record = read_run(path, mode, conditions)
            record["seconds"] = time.monotonic() - start
            verify_device(record["device"], args.backend, args.adapter)
            require(not runs or all(record[k] == runs[0][k] for k in ("device", "business")),
                    f"adapter or workload drifted in {path}")
            group.append(record)
            runs.append(record)
            print(path.name, record["metrics"]["uiNs"]["p50"], flush=True)
        groups.append(group)
        if len(groups) == 1:
            calibration = compare(groups, "H", "H")
            (root / "noise.json").write_text(json.dumps(calibration, indent=2), encoding="utf-8")
    require(len({r["header"]["run"] for r in runs}) == len(runs), "reused run id")
    result = {"runs": runs, "calibration": calibration,
              "contrasts": {pair: compare(groups[1:], *pair) for pair in ("HC", "HE", "CE")}}
    (root / "comparison.json").write_text(json.dumps(result, indent=2), encoding="utf-8")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--viewer", type=Path, required=True)
    parser.add_argument("--backend", choices=("vulkan", "d3d12"), required=True)
    parser.add_argument("--adapter", required=True)
    parser.add_argument("--window-fps", help="Viewer limit in Hz or uncapped for every run")
    parser.add_argument("--vsync", choices=("on", "off"), help="Viewer presentation for every run")
    parser.add_argument("--output", type=Path, required=True)
    run(parser.parse_args())
