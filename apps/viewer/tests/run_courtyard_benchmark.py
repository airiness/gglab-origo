"""Check a continuous offscreen workload or measure its same-binary paired noise."""

import argparse
import hashlib
import json
from pathlib import Path
import statistics
import subprocess
import sys

from viewer_test_support import (
    PREFIX, artifact_hashes, require, validation_environment, validation_evidence, work_request,
)


def run_once(command, args, path, *, expected_full=0):
    env = validation_environment(args.backend, args.validate)
    if not args.validate:
        for key in ("VK_INSTANCE_LAYERS", "VK_LOADER_LAYERS_ENABLE", "VK_LOADER_LAYERS_ALLOW",
                    "VK_LOADER_DEBUG"):
            env.pop(key, None)
        env.update(VK_LOADER_LAYERS_DISABLE="~all~", ORIGO_D3D12_DEBUG_LAYER="0")
    with path.open("xb") as log:
        result = subprocess.run(command, stdout=log, stderr=subprocess.STDOUT, env=env, timeout=180)
    require(result.returncode == 0, f"Viewer exited with {result.returncode}: {path}")
    text = path.read_text(encoding="utf-8", errors="replace")
    records = [json.loads(line[len(PREFIX):]) for line in text.splitlines() if line.startswith(PREFIX)]
    require([r["event"] for r in records] == ["device", "courtyard-benchmark", "complete"]
            and records[-1]["status"] == "passed", f"unexpected Viewer events: {path}")
    device, batch, _ = records
    adapter = device["adapter"]
    require(device["backend"] == args.backend and args.adapter.lower() in
            (adapter.get("luid"), adapter.get("uuid")), f"wrong device: {device}")
    if args.validate:
        batch["validation"] = validation_evidence(text, args.backend, True)
    else:
        require("ORIGO_D3D12_VALIDATION" not in text and "VUID-" not in text,
                f"unexpected validation output: {path}")
        require(device["configuration"] in ("Develop", "Release"), "expected an optimized Viewer")

    mode, capacity = work_request(args.geometry_work, 25) if args.geometry_work else ("None", None)
    n = args.frames
    require(batch["schemaVersion"] == 1 and batch["shot"] == args.shot
            and batch["extent"] == [args.height * 16 // 9, args.height]
            and batch["warmup"] == args.warmup and batch["frames"] == n
            and batch["outputSlots"] == 2 and batch["inspection"] == mode
            and batch["capacity"] == capacity, f"wrong workload: {path}")
    require(batch["firstSequence"] == args.warmup + 1
            and batch["lastSequence"] == args.warmup + n
            and batch["lastOutputPoint"] - batch["firstScenePoint"] == 2 * n - 1
            and batch["draws"] == 25 * n and batch["triangles"] == 4250 * n
            and batch["composites"] == n and batch["tableBytes"] == 0
            and batch["observations"] == (n - expected_full if args.geometry_work else 0)
            and batch["budgetFull"] == expected_full, f"incomplete or changed work: {path}")
    require(0 < batch["submittedNs"] <= batch["completedNs"] <= batch["collectedNs"],
            f"invalid host clock boundaries: {path}")
    return device, batch


def run(args):
    viewer = args.viewer.resolve()
    command = [str(viewer), "--backend", args.backend, "--adapter", args.adapter,
               "--courtyard-shot", args.shot, "--benchmark-offscreen",
               str(args.warmup), str(args.frames), str(args.height)]
    if args.geometry_work:
        command.extend(("--geometry-work", args.geometry_work))
    artifacts = artifact_hashes(viewer, overlay=False)
    args.output.mkdir(parents=True, exist_ok=False)
    manifest = {"schemaVersion": 1, "command": command, "artifacts": artifacts, "runs": []}
    deltas = []
    for pair in range(1 if args.validate else args.pairs):
        costs = {}
        for side in ("check",) if args.validate else ("AB" if pair % 2 == 0 else "BA"):
            log = args.output / f"{pair + 1:02}-{side}.log"
            device, batch = run_once(command, args, log)
            require(manifest.setdefault("device", device) == device, "device or build changed")
            inputs = {key: batch[key] for key in (
                "shot", "animationPhaseSeconds", "extent", "worldToView", "verticalFovRadians",
                "nearPlaneMeters", "clearColor", "light", "inspection", "capacity",
                "outputSlots", "warmup", "frames")}
            digest = hashlib.sha256(json.dumps(inputs, sort_keys=True).encode()).hexdigest()
            require(manifest.setdefault("inputSha256", digest) == digest, "inputs changed")
            costs[side] = batch["completedNs"] / args.frames
            manifest["runs"].append({"log": log.name, "pair": pair + 1, "side": side, "batch": batch})
        if not args.validate:
            deltas.append(100 * (costs["B"] - costs["A"]) / costs["A"])
    require(artifact_hashes(viewer, overlay=False) == artifacts, "Viewer or shaders changed")
    if not args.validate:
        times = [r["batch"]["completedNs"] / args.frames for r in manifest["runs"]]
        manifest["noise"] = {
            "medianNsPerUnit": statistics.median(times), "minNsPerUnit": min(times),
            "maxNsPerUnit": max(times), "pairedDeltaPercent": deltas,
            "medianDeltaPercent": statistics.median(deltas),
            "medianAbsoluteDeltaPercent": statistics.median(map(abs, deltas)),
            "maxAbsoluteDeltaPercent": max(map(abs, deltas)),
        }
    (args.output / "manifest.json").write_text(json.dumps(manifest, indent=2) + "\n", encoding="utf-8")
    print(args.output, manifest.get("noise", "validation passed"))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--viewer", type=Path, required=True)
    parser.add_argument("--backend", choices=("vulkan", "d3d12"), required=True)
    parser.add_argument("--adapter", required=True)
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--shot", choices=("overview", "reverse", "reverse-edited"), default="overview")
    parser.add_argument("--geometry-work", help="auto or a capacity; prefix with detailed: for checks")
    parser.add_argument("--height", type=int, choices=(1080, 1440), default=1080)
    parser.add_argument("--warmup", type=int, default=240)
    parser.add_argument("--frames", type=int, default=1000)
    mode = parser.add_mutually_exclusive_group()
    mode.add_argument("--pairs", type=int, default=6)
    mode.add_argument("--validate", action="store_true", help="one strict validation run, no noise estimate")
    args = parser.parse_args()
    if args.warmup < 2 or args.frames < 1 or args.pairs < 1:
        parser.error("need at least two warm-up units, one measured unit and one pair")
    try:
        run(args)
    except (OSError, ValueError, KeyError, subprocess.TimeoutExpired) as error:
        sys.exit(f"Courtyard benchmark failed: {error}")


if __name__ == "__main__":
    main()
