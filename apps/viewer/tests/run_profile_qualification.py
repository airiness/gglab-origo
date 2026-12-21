"""Qualify continuous courtyard profiling on one fixed adapter, one process per sample."""

import argparse
import hashlib
import json
import math
from pathlib import Path
import random
import statistics
import subprocess
import time

from run_courtyard_benchmark import run_once
from viewer_test_support import artifact_hashes, require

MODES = {"B0": None, "B1": None, "P0": None, "P1": "counters", "P2": "scopes",
         "P3": "both", "P4": "graph", "P5": "all", "subset": "selected"}
# Work request, steady dispatches, readback bytes, timed passes including the composite.
WORK = {"direct": (None, 0, 0, 2), "statistics": ("auto", 3, 48, 8),
        "full": ("detailed:auto", 7, 3248, 15), "limited": ("detailed:8", 7, 1344, 15),
        "zero": ("detailed:0", 5, 448, 11)}
SEED = 41791
RESAMPLES = 2000
# Independent expectations for a steady courtyard composite. The optional wait
# adds a scope; the five edit-failure gauges are absent on a successful operation.
SCOPES = 4 + 3 + 2 * 2  # operation/poll/scene/output, Render, record/submit for two graphs
COUNTERS = 21 + 5 + 9 + 8 + 6  # work, publication, raster, scene graph, output graph
HISTORY = 1024
# Compare every tier to Off, and change only one factor for the adjacent contrasts.
CONTRASTS = [("B0", "B1"), ("B1", "P0"), ("P1", "P3"), ("P2", "P3"), ("P3", "P4"),
             ("P4", "P5"), ("P4", "subset"), ("subset", "P5"), ("noCopy", "P4")]
INPUT = ("shot", "animationPhaseSeconds", "extent", "worldToView", "verticalFovRadians",
         "nearPlaneMeters", "clearColor", "light", "inspection", "capacity", "outputSlots",
         "warmup", "frames", "firstSequence", "lastSequence", "firstScenePoint", "lastOutputPoint",
         "draws", "triangles", "composites", "tableBytes")


def verify(batch, tier, work, full):
    mode = "graph" if tier == "noCopy" else MODES[tier]
    if not mode:
        require("coverage" not in batch, "unexpected recording")
        return
    c = batch["coverage"]
    n = batch["frames"]
    _, dispatches, size, passes = WORK[work]
    delivered = n - full if size else 0
    capacity = batch["capacity"] if size else 0
    require(c["mode"] == mode and c["operations"] == n and c["firstSequence"] == batch["firstSequence"]
            and c["history"] == HISTORY
            and c["evicted"] == max(0, batch["warmup"] + n - c["history"])
            and c["scopes"] == (0 if mode == "counters" else SCOPES * n + batch["reuseWaits"])
            and c["counters"] == (0 if mode == "scopes" else COUNTERS * n), "wrong CPU or history coverage")
    gpu = mode in ("graph", "selected", "all")
    # Six Detailed copy passes disappear for a denied group in the full-capacity fixture.
    timed = passes * n - full * 6 if mode == "all" else 2 * n if mode == "selected" else 0
    require(c["graphs"] == (2 * n if gpu else 0) and c["passes"] == timed
            and c["markers"] == 2 * (c["graphs"] + timed), "unexpected timestamp coverage")
    require(c["work"] == delivered and c["budgetFull"] == full
            and c["requested"] == 25 * delivered and c["effective"] == capacity * delivered
            and c["dropped"] == (25 - capacity) * delivered, "wrong work coverage")
    if mode != "scopes":
        require(c["dispatches"] == dispatches * n and c["bufferCopyBytes"] == size * delivered,
                "unexpected dispatch or readback volume")


def contrast(blocks, a, b):
    pairs = []
    for block in blocks:
        chosen = [r for r in block if r["tier"] in (a, b)]
        require(len(chosen) == (2 if a == b else 4), "incomplete block")
        for x, y in zip(chosen[::2], chosen[1::2]):
            left, right = (x, y) if x["tier"] == a else (y, x)
            first, second = left["batch"], right["batch"]
            require(left["input"] == right["input"], "changed input")
            if a != "noCopy":
                require(first["observations"] == second["observations"]
                        and first["budgetFull"] == second["budgetFull"], "coverage changed")
            pair = {"order": "AB" if left is x else "BA", "a": left["file"], "b": right["file"]}
            for key in ("completedNs", "collectedNs"):
                delta = second[key] - first[key]
                pair[key] = {"ns": delta / first["frames"], "percent": 100 * delta / first[key]}
            pairs.append(pair)

    def effect(clock, unit):
        diffs = [p[clock][unit] for p in pairs]
        result = {"median": statistics.median(diffs), "medianAbsolute": statistics.median(map(abs, diffs))}
        if a != b:
            for direction in ("AB", "BA"):
                result[direction] = statistics.median(p[clock][unit] for p in pairs if p["order"] == direction)
        groups = [[v] for v in diffs] if a == b else list(zip(diffs[::2], diffs[1::2]))
        rng = random.Random(SEED)
        medians = sorted(statistics.median(v for group in rng.choices(groups, k=len(groups)) for v in group)
                         for _ in range(RESAMPLES))
        result["interval95"] = [medians[math.ceil(p * RESAMPLES) - 1] for p in (.025, .975)]
        return result

    return {"pairs": pairs, "effects": {
        clock: {unit: effect(clock, unit) for unit in ("ns", "percent")}
        for clock in ("completedNs", "collectedNs")}}


def run(args):
    root = args.output.resolve()
    root.mkdir(parents=True, exist_ok=False)
    args.shot = "overview"
    args.validate = args.suite == "check"
    viewers = {"P0": args.viewer.resolve()}
    for key, path in (("B0", args.baseline), ("B1", args.removed), ("noCopy", args.no_copy)):
        if path:
            viewers[key] = path.resolve()
    require(("B0" in viewers) == ("B1" in viewers), "supply both baseline and removed builds")
    require(not args.endpoints or (args.suite == "compare" and not args.baseline and not args.no_copy),
            "endpoints compare only the supplied viewer")
    require(args.suite != "soak" or (not args.baseline and not args.no_copy),
            "soak exercises only the supplied viewer")
    require(not args.no_copy or args.work == "full", "no-copy control requires full Detailed")
    require(args.frames > 0 and args.warmup >= 2 and args.blocks >= 2, "invalid batch plan")
    if args.suite == "compare":
        require(args.frames <= HISTORY, "use soak for batches that need in-loop coverage checks")
    if args.suite == "soak":
        require(args.frames >= 4 * HISTORY, "soak must exercise multiple history wraps")
    tiers = [t for t in MODES if t not in ("B0", "B1") or t in viewers]
    if args.endpoints:
        tiers = ["P0", "P5"]
    if args.no_copy:
        tiers.append("noCopy")
    orders = []
    for block in range(args.blocks):
        # Rotate the starting tier to avoid always making the same contrast adjacent.
        start = block % len(tiers)
        forward = tiers[start:] + tiers[:start]
        if block % 2:
            forward.reverse()
        orders.append(forward + forward[::-1])

    def binaries():
        return {key: {"path": str(path), "hashes": artifact_hashes(path, overlay=False, detailed=True)}
                for key, path in viewers.items()}

    plan = {"args": vars(args).copy(), "binaries": binaries(), "blocks": orders if args.suite == "compare" else [],
            "calibrationPairs": 5 if args.suite == "compare" else 0,
            "statistics": "B minus A, ns/unit and percent, paired median, percentile interval by block",
            "seed": SEED, "resamples": RESAMPLES, "acceptance": "complete matched coverage; no exclusions"}
    (root / "plan.json").write_text(json.dumps(plan, indent=2, default=str), encoding="utf-8")
    runs = []
    inputs = {}

    def sample(tier, work, pressure=False):
        viewer = viewers.get(tier, viewers["P0"])
        flags = ["--backend", args.backend, "--adapter", args.adapter, "--courtyard-shot", args.shot]
        mode = "graph" if tier == "noCopy" else MODES[tier]
        flags.extend(["--benchmark-profile", mode] if mode else ["--benchmark-offscreen"])
        flags.extend(map(str, (args.warmup, args.frames, args.height)))
        args.geometry_work = WORK[work][0]
        if args.geometry_work:
            flags.extend(["--geometry-work", args.geometry_work])
        full = args.frames if tier == "noCopy" else 0
        if pressure:
            flags.extend(["--work-budget", "3248", "--work-poll-interval", "2"])
            full = args.frames // 2
        path = root / f"{len(runs):03}-{tier}-{work}.log"
        started = time.monotonic()
        device, batch = run_once([str(viewer), *flags], args, path, expected_full=full)
        verify(batch, tier, work, full)
        require(not runs or device == runs[0]["device"], "changed adapter, driver or build type")
        # The pre-instrumentation build predates export of the deployment and budget fields.
        if tier != "B0":
            require(batch["compactShaders"] == (work != "direct")
                    and batch["detailedShaders"] == (work not in ("direct", "statistics"))
                    and batch["workBudgetGroups"] == 2
                    and batch["workBudgetBytes"] == (3248 if pressure else
                        {"direct": 0, "statistics": 96}.get(work, 8192)), "wrong deployment or budget")
        signature = {key: batch[key] for key in INPUT}
        signature["workPollInterval"] = batch.get("workPollInterval", 1)
        digest = hashlib.sha256(json.dumps(signature, sort_keys=True).encode()).hexdigest()
        require(inputs.setdefault((work, pressure), digest) == digest, "input or submission drift")
        row = {"file": path.name, "tier": tier, "work": work, "flags": flags, "device": device,
               "input": digest, "batch": batch, "processSeconds": time.monotonic() - started}
        runs.append(row)
        return row

    evidence = {"runs": runs}
    if args.suite == "check":
        for work in WORK:
            for tier in tiers if work == "full" else ("P0", "P5"):
                sample(tier, work)
        for tier in ("P0", "P5"):
            sample(tier, "full", pressure=True)
    elif args.suite == "soak":
        sample("P5", args.work)
    else:
        pilot = [[sample("P0", args.work) for _ in range(2)] for _ in range(5)]
        evidence["noise"] = contrast(pilot, "P0", "P0")
        (root / "noise.json").write_text(json.dumps(evidence["noise"], indent=2), encoding="utf-8")
        blocks = [[sample(tier, args.work) for tier in order] for order in orders]
        comparisons = [("P0", t) for t in tiers if t.startswith("P") and t != "P0"] + CONTRASTS
        evidence["contrasts"] = {a + "-" + b: contrast(blocks, a, b)
                                 for a, b in comparisons if a in tiers and b in tiers}
    require(binaries() == plan["binaries"], "deployment changed during run")
    (root / "result.json").write_text(json.dumps(evidence, indent=2), encoding="utf-8")
    print(root.name, len(runs), "runs verified", flush=True)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--viewer", required=True, type=Path)
    parser.add_argument("--baseline", type=Path)
    parser.add_argument("--removed", type=Path)
    parser.add_argument("--no-copy", type=Path, help="isolated test build denying readback reservations")
    parser.add_argument("--backend", choices=("vulkan", "d3d12"), required=True)
    parser.add_argument("--adapter", required=True)
    parser.add_argument("--suite", choices=("check", "compare", "soak"), required=True)
    parser.add_argument("--work", choices=WORK, default="full")
    parser.add_argument("--height", type=int, choices=(1080, 1440), default=1080)
    parser.add_argument("--warmup", type=int, default=120)
    parser.add_argument("--frames", type=int, default=900)
    parser.add_argument("--blocks", type=int, default=5)
    parser.add_argument("--endpoints", action="store_true", help="compare only Off and all passes")
    parser.add_argument("--output", type=Path, required=True)
    run(parser.parse_args())
