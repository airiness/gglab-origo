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

from viewer_test_support import PREFIX, artifact_hashes, require, validation_environment

MODES = {"H": "hidden", "C": "compact", "E": "expanded"}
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
    for block in blocks:
        pair = [r for r in block if r["mode"] in (a, b)]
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


def read_run(path, mode):
    events = [json.loads(line[len(PREFIX):]) for line in path.read_text(encoding="utf-8").splitlines()
              if line.startswith(PREFIX)]
    device, header, *rows, done = events
    require(device["event"] == "device" and header["event"] == "display-measurement"
            and done["status"] == "passed" and header["mode"] == MODES[mode], "wrong run")
    require(len(rows) == header["peakSamples"] == 420 and header["members"] == 300
            and header["warmup"] == 120 and header["held"] == rows[59]["operation"]
            and header["toolHeight"] == 405, "changed measurement/selection")
    inputs = []
    samples = []
    previous = rows[119]
    for n, row in enumerate(rows[120:], 121):
        scene, output, cost = row["scene"], row["output"], row["cost"]
        require(row["valid"] and row["presented"] and not row["retained"]
                and row["extent"] == [1000, 780] and n == row["sequence"] == row["step"]
                and row["configuration"] == 1 and row["color"] == row["import"]
                and row["draws"] == 25 and row["uploads"] == 0
                and row["startNs"] - previous["startNs"] == row["intervalNs"]
                and "ns" in scene and "ns" in output and scene["point"] == row["producer"]
                and output["point"] == scene["point"] + 1
                and len(scene["passes"]) == 1 and len(output["passes"]) == 2,
                f"wrong path or missing timing at {n} in {path}")
        previous = row
        signature = {k: row[k] for k in ("camera", "extent", "fov", "revision", "draws",
                                          "triangles", "uploads", "sequence", "color", "producer")}
        signature["passes"] = [p[0] for p in scene["passes"] + output["passes"]]
        signature["commands"] = {k: v for k, v in cost.items() if k not in ("uiNs", "output.draws")}
        inputs.append(signature)
        samples.append({"uiNs": cost["uiNs"], "sceneNs": scene["ns"], "outputNs": output["ns"],
                        "overlayNs": output["passes"][1][1], "draws": cost["output.draws"],
                        "vertices": row["vertices"], "indices": row["indices"],
                        "intervalNs": row["intervalNs"], "eventWaitNs": row["eventWaitNs"],
                        "deliveryNs": row["deliveryNs"], "ageNs": output["ageNs"],
                        "sceneAgeNs": scene["ageNs"], "ageSteps": output["ageSteps"]})
    return {"mode": mode, "file": path.name, "header": header, "device": device,
            "business": digest(inputs), "metrics": {k: stats([s[k] for s in samples]) for k in samples[0]}}


def run(args):
    root = args.output.resolve()
    root.mkdir(parents=True, exist_ok=False)
    viewer = args.viewer.resolve()
    env = validation_environment(args.backend, False)
    for key in ("ORIGO_D3D12_DEBUG_LAYER", "VK_INSTANCE_LAYERS", "VK_LOADER_LAYERS_ENABLE"):
        env.pop(key, None)
    plan = {"backend": args.backend, "adapter": args.adapter, "viewer": artifact_hashes(viewer, overlay=True),
            "validation": "off", "seed": SEED, "pilot": CALIBRATION, "blocks": BLOCKS,
            "warmup": 120, "members": 300, "input": "paused courtyard, no interaction",
            "statistic": "median paired delta of per-run nearest-rank p50, 2000 block resamples",
            "decision": "descriptive only; require complete matched coverage, no outlier removal"}
    (root / "plan.json").write_text(json.dumps(plan, indent=2), encoding="utf-8")
    runs = []
    groups = []
    for order in (CALIBRATION, *BLOCKS):
        group = []
        for mode in order:
            path = root / f"{len(runs):02d}-{mode}.log"
            command = [viewer, "--backend", args.backend, "--adapter", args.adapter,
                       "--measure-display", MODES[mode]]
            start = time.monotonic()
            with path.open("wb") as log:
                subprocess.run(command, env=env, cwd=root, stdout=log, stderr=subprocess.STDOUT,
                               timeout=60, check=True)
            record = read_run(path, mode)
            record["seconds"] = time.monotonic() - start
            require(record["device"]["backend"] == args.backend and
                    (not runs or all(record[k] == runs[0][k] for k in ("device", "business"))),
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
    parser.add_argument("--output", type=Path, required=True)
    run(parser.parse_args())
