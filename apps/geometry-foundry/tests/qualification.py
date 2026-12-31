"""Plan and independently audit the Foundry continuous offscreen acceptance trials."""

import argparse
from collections import Counter
from dataclasses import dataclass
import json
import math
from pathlib import Path
import random
import statistics
import sys


def check(condition, reason):
    if not condition:
        raise ValueError(reason)


def exact(actual, expected, reason):
    check(type(actual) is type(expected) and actual == expected, reason)


def uint(x):
    check(type(x) is int and x >= 0, "expected unsigned count")
    return x


def settings(**changes):
    p = dict(rounds=0, seconds=0, objects=10, turnover=0, moving=0, outside=0, peak=0,
             capacity=64, sample=1, phase=0, track=0, poll=1, cull=False, prepared=False,
             history=False, timing=False, counters=True, bookmark=False, material=False,
             shortMesh=False, offset=0., distance=5., inspection="detailed", warm=120, n=300,
             width=1920, height=1080)
    p.update(changes)
    return p


def cycle(seconds=0):
    return settings(rounds=32, seconds=seconds, width=320, height=180, history=True,
                    timing=True, track=1)


def studies():
    storm = settings(moving=1, inspection="off")
    pressure = settings(timing=True)
    space = dict(pressure, outside=5)
    clipped = dict(space, capacity=24)
    lab = settings(objects=256, moving=16, inspection="off", counters=False)
    history = dict(lab, history=True)
    scopes = dict(history, timing=True, counters=True)
    counts = dict(scopes, inspection="statistics")
    book = dict(counts, bookmark=True)
    # Each entry fixes the two complete plans, including intentional changes in coverage.
    return {
        "storm": {
            "noise": (storm, storm),
            "peak": (storm, dict(storm, peak=128)),
            "movement": (storm, dict(storm, moving=10)),
            "renewal": (storm, dict(storm, turnover=4)),
            "batch": (storm, dict(storm, n=600)),
            "stride": (storm, dict(storm, sample=2)),
            "phase": (dict(storm, sample=2), dict(storm, sample=2, phase=1)),
        },
        "pressure": {
            "noise": (pressure, pressure),
            "below": (dict(pressure, capacity=63), pressure),
            "above": (pressure, dict(pressure, capacity=65)),
            "distribution": (pressure, dict(pressure, shortMesh=True, objects=12)),
            "material": (pressure, dict(pressure, material=True)),
        },
        "space": {
            "noise": (space, space),
            "open": (space, dict(space, cull=True)),
            "clipped": (clipped, dict(clipped, cull=True)),
            "far": (dict(space, offset=65536.), dict(space, offset=65536., cull=True)),
            "inside": (dict(space, outside=0), dict(space, outside=0, cull=True)),
            "edge": (dict(space, distance=3.55), dict(space, distance=3.55, cull=True)),
        },
        "lab": {
            "noise": (lab, lab),
            "inputs": (dict(lab, prepared=True), lab),
            "history": (lab, history),
            "scopes": (history, scopes),
            "statistics": (scopes, counts),
            "bookmark": (counts, book),
            "one": (book, dict(book, track=1)),
            "sixteen": (dict(book, track=1), dict(book, track=16)),
            "all": (dict(book, track=16), dict(book, track=256)),
            "details": (dict(book, track=256), dict(book, track=256, inspection="detailed")),
        },
        "wide": {
            "noise": (dict(pressure, width=2560, height=1440),) * 2,
            "above": (dict(pressure, width=2560, height=1440),
                      dict(pressure, width=2560, height=1440, capacity=65)),
        }
    }


def schedule(group, blocks):
    check(blocks >= 3, "need at least six pairs")
    for name, plans in studies()[group].items():
        for b in range(blocks):
            order = "BAAB" if b % 2 else "ABBA"
            for j, side in enumerate(order):
                yield f"{name}-{b}-{j}-{side}", plans[side == "B"]


def read(path):
    return json.loads(path.read_bytes())


def validate_plan(plan):
    defaults = settings()
    check(plan.keys() == defaults.keys(), "wrong plan fields")
    for name, value in defaults.items():
        if type(value) is int:
            uint(plan[name])
        elif type(value) is float:
            check(type(plan[name]) in (int, float) and math.isfinite(plan[name]), name)
        else:
            check(type(plan[name]) is type(value), name)
    check(0 < plan["objects"] <= 256 and plan["capacity"] <= 3072 and
          plan["objects"]+plan["peak"] <= 512 and
          plan["moving"]+plan["outside"]+plan["turnover"] <= plan["objects"] and
          plan["phase"] < plan["sample"] <= 4 and 1 <= plan["poll"] <= 4 and
          plan["inspection"] in ("off", "statistics", "detailed") and
          8 <= plan["warm"] <= 10000 and 1 <= plan["n"] <= 10000, "invalid plan")
    if plan["rounds"]:
        exact(plan, cycle(plan["seconds"]), "unexpected cycle")
    else:
        exact(plan["seconds"], 0, "missing cycles")
        check(not plan["prepared"] or (plan["sample"] == 1 and not plan["track"] and
                                      not plan["history"]), "unsupported prepared input")
        check(not plan["cull"] or (not plan["shortMesh"] and plan["distance"] in (3.55, 5.)),
              "outside the reference cohorts")


@dataclass
class Progress:
    """One host Run, including its warm-up and every drained batch."""
    point: int = 0
    submission: int = 0
    revision: int = 0


def work_bytes(mode, maps, capacity):
    # Counts, bucket and diagnostics, then fixed items and list/check pairs.
    return 48 + (16*maps + 112*capacity if mode == "detailed" else 0)


def commands(unit, meta, mode, maps_written):
    """Reconstruct this fixture's scene graph, excluding the separate output graph."""
    def groups(n):
        return (n+63)//64

    initial = unit["seq"] == 1
    edits = uint(unit["edits"])
    # Scene tables use 112/64/48/32 bytes per update. Both geometry and
    # material definitions are created once, independently of residency.
    definitions = 2 if initial else 0
    exact(unit["upload"], 112*edits + (64+48)*definitions + 32*maps_written,
          "scene scatter volume")
    compute = {}
    copies = set()
    for table, limit, count in (("instances", meta["slots"], edits),
                                ("geometries", 2, definitions),
                                ("materials", 2, definitions),
                                ("material maps", meta["maps"], maps_written)):
        if initial:
            compute[f"Clear scene table ({table})"] = groups(limit)
        if count:
            compute[f"Scatter scene table ({table})"] = groups(count)

    # Each cube uses a 432-byte stream and a 32-byte address. Both section
    # layouts pad to 48 bytes. The cycle's first burst uses both geometries.
    cubes = 0
    if initial:
        cubes = 2 if unit["draws"] == 6*unit["live"]-1 else 1
    exact(unit["geometryBytes"], cubes*432, "geometry upload")
    copy_size = cubes*(32+432+48)
    if cubes:
        compute["Clear geometry"] = groups(meta["geometryLimit"]//16)
        copies.add("Upload geometry")

    capacity = unit["C"]
    detailed = mode == "detailed"
    if mode != "off":
        compute["Clear compact work"] = groups(max(capacity, 1))
        compute["Append work"] = groups(meta["slots"])
        compute["Finalize work"] = 1
    if detailed:
        compute["Clear fixed work"] = groups(meta["maps"])
        compute["Build fixed work"] = groups(meta["slots"])
        if capacity:
            compute["Clear work checks"] = groups(capacity)
            if unit["live"]:
                compute["Consume work"] = groups(capacity)
    if unit["admission"] == 1:
        copy_size += work_bytes(mode, meta["maps"], capacity)
        copies.update(("Copy work counts", "Copy work bucket", "Copy work diagnostics"))
        if detailed:
            copies.add("Copy fixed work")
            if capacity:
                copies.update(("Copy compact work", "Copy work checks"))
    return compute, copies, copy_size


def check_times(unit, meta, seq, prior, totals, mode, maps_written):
    key = unit["execution"]
    check(type(key) is list and len(key) == 4 and uint(key[0]) == meta["run"] and
          uint(key[1]) == seq and prior < uint(key[2]) < uint(key[3]), "wrong timing owner")
    ticks = unit["cpuTicks"]
    check(type(ticks) is list and len(ticks) == 5, "missing CPU coverage")
    for field, value in zip(("freeze", "build", "compile", "record", "enqueue"), ticks):
        totals[field+"Ns"] += uint(value)*1e9/meta["ticksPerSecond"]
    check(type(unit["passes"]) is list and unit["passes"], "missing passes")
    names = Counter()
    for name, ns in [*unit["passes"], ("total", unit["gpuNs"])]:
        check(type(ns) in (int, float) and math.isfinite(ns) and ns >= 0, "invalid interval")
        names[name] += 1
        totals["gpu."+name] += ns
    compute, copies, copy_size = commands(unit, meta, mode, maps_written)
    expected = {"Geometry Pass", "total", *compute, *copies}
    for name in sorted(expected | names.keys()):
        exact(names[name], int(name in expected), "wrong pass coverage: "+name)
    exact(unit["dispatches"], len(compute), "wrong dispatch count")
    exact(unit["groups"], sum(compute.values()), "wrong dispatch groups")
    exact(unit["copies"], copy_size, "wrong copy volume")
    for name in ("groups", "dispatches", "copies"):
        totals[name] += uint(unit[name])
    return key[3]


def expected(plan, index, tick):
    """Count cohorts directly from the recipe, including deaths before publication."""
    if index is not None:
        initial = 10 if index % 2 == 0 else 32
        alive = (initial if tick <= 6 else 0) + 2*max(0, min(13, tick)-max(1, tick-5))
        births = initial if tick == 1 else 2 if tick <= 13 else 0
        deaths = (initial if tick == 7 else 0) + (2 if 7 <= tick <= 18 else 0)
        draws = 5*alive if index % 4 == 1 else 6*alive - int(tick <= 6)
        return alive, births, deaths, draws, (7, 0, 64, 3072)[(tick-1)//5]
    live = plan["objects"] + (plan["peak"] if tick <= 4 else 0)
    return live, None, None, live * (5 if plan["shortMesh"] else 6), plan["capacity"]


def verify_batch(meta, plan, batch, start, progress, index=None):
    count = 20 if index is not None else plan["n"] if start else plan["warm"]
    exact(batch["first"], start+1, "bad starting sequence")
    exact(batch["count"], count, "incomplete target")
    check(0 < uint(batch["t1"]) <= uint(batch["t2"]) <= uint(batch["t3"]), "invalid clock")
    check(type(batch["units"]) is list and len(batch["units"]) == count, "incomplete batch")
    check(type(batch["pending"]) is list and list(map(uint, batch["pending"])) == [0, 0, 0]
          and uint(batch["peakGroups"]) <= 2 and
          uint(batch["peakBytes"]) <= meta["workLimit"] and uint(batch["peakTiming"]) <= 8,
          "outstanding observations")
    totals = Counter()
    mode = plan["inspection"]
    poll = plan["poll"] if index is None else (4 if index % 4 >= 2 else 1)
    outstanding = []
    peak_groups = peak_bytes = 0
    for offset, u in enumerate(batch["units"], 1):
        seq = start+offset
        exact(u["seq"], seq, "wrong publication")
        check(progress.point < uint(u["scenePoint"]) < uint(u["outputPoint"]), "wrong output owner")
        progress.point = u["outputPoint"]
        check(uint(u["revision"]) >= progress.revision, "revision moved backwards")
        progress.revision = u["revision"]
        tick = offset if index is not None else plan["phase"]+seq*plan["sample"]
        live, births, deaths, draws, capacity = expected(plan, index, tick)
        for field, wanted in (("live", live), ("draws", draws), ("C", capacity),
                              ("triangles", 12*live), ("births", births), ("deaths", deaths)):
            if wanted is not None:
                exact(u[field], wanted, "unexpected "+field)
        if index is not None:
            exact(u["admission"], 2 if index % 4 >= 2 and (offset-1) % 4 >= 2 else 1,
                  "poll or budget pattern")
        admission = uint(u["admission"])
        check(admission in ((0,) if mode == "off" else (1, 2)), "invalid selection")
        exact("work" in u, admission == 1, "missing or unexpected work")
        # Age counts later submissions already present at delivery, so the
        # last occupied offset is inclusive. Poll occurs before the next unit.
        outstanding = [(end, size) for end, size in outstanding if end >= offset]
        age = uint(u["age"])
        if admission == 1:
            end = offset + age
            check(end == count or (end < count and end % poll == 0), "impossible delivery")
            outstanding.append((end, work_bytes(mode, meta["maps"], capacity)))
            peak_groups = max(peak_groups, len(outstanding))
            peak_bytes = max(peak_bytes, sum(size for _, size in outstanding))
            totals["delivered"] += 1
            check(type(u["work"]) is list and len(u["work"]) == 6, "work structure")
            tested, passed, requested, effective, dropped, fallback = map(uint, u["work"])
            outside = (plan["outside"] if plan["cull"] and plan["distance"] > 4 else 0)
            # Edge cohort straddles the side plane, with its centre still inside.
            exact(tested, live, "tested")
            exact(passed, live-outside, "passed")
            exact(requested, draws-6*outside, "requests")
            exact(effective, min(requested, capacity), "effective")
            exact(dropped, requested-effective, "dropped")
            exact(fallback, 0, "unexpected numerical fallback")
            exact(u["checked"], effective if mode == "detailed" else 0, "consumer coverage")
            for key, value in zip(("tested", "passed", "R", "E", "D"), u["work"]):
                totals[key] += value
        else:
            exact(age, 0, "unexpected delivery age")
            # Even two maximum-size groups fit this fixture's byte budget.
            if admission == 2:
                exact(len(outstanding), meta["depth"], "refusal without outstanding work")
            exact(u["checked"], 0, "unexpected checks")
            totals["missing"] += int(admission == 2)
        if plan["timing"]:
            if seq == 1 or tick == 1:
                maps_written = draws
                exact(u["edits"], live, "initial instance updates")
            elif index is not None:
                maps_written = births * (5 if index % 4 == 1 else 6)
                # The first burst stays still until T7. Later births move
                # every tick, and each death contributes one more removal.
                stationary = (10 if index % 2 == 0 else 32) if tick <= 6 else 0
                exact(u["edits"], live - stationary + deaths, "cycle instance updates")
            else:
                # Replace one cohort every four ticks, even with sparse sampling.
                renewed = (tick-1) % 4 < plan["sample"]
                maps_written = plan["turnover"] * (5 if plan["shortMesh"] else 6) if renewed else 0
            progress.submission = check_times(u, meta, seq, progress.submission, totals,
                                              mode, maps_written)
        else:
            check(not {"gpuNs", "passes", "execution", "cpuTicks", "dispatches", "groups",
                       "copies"}.intersection(u), "unexpected timings")
        for name in ("draws", "triangles", "upload", "edits", "prepareNs", "editNs", "submitNs",
                     "geometryBytes", "waitNs", "checked"):
            totals[name] += uint(u[name])
        check(u["editNs"] <= u["prepareNs"], "edit outside preparation")
    # Same host clock, sequential intervals. Editing is nested in preparation.
    # CPU scopes and GPU ranges are not extra elapsed time.
    check(totals["waitNs"] + totals["prepareNs"] + totals["submitNs"] <= batch["t1"],
          "submission clock shorter than host work")
    exact(batch["peakGroups"], peak_groups, "wrong peak groups")
    exact(batch["peakBytes"], peak_bytes, "wrong peak bytes")
    # Before the first Poll every timed submission still owns a page.
    # Timer completion can trail Work, even without readback.
    if plan["timing"]:
        check(min(count, poll) <= batch["peakTiming"] <= count, "wrong peak timing")
    else:
        exact(batch["peakTiming"], 0, "unexpected timing pages")
    exact(batch["missing"], totals["missing"], "incorrect refusal count")
    exact(batch["delivered"], totals["delivered"], "incorrect observation count")
    if plan["counters"]:
        exact(batch["counts"]["failed"], 0, "failed edits")
    if index is not None:
        burst = 32 if index % 2 else 10
        for k, v in (("round", index), ("peakBurst", burst), ("shortMesh", index % 4 == 1),
                     ("poll", 4 if index % 4 >= 2 else 1), ("live", 0), ("births", 24+burst),
                     ("deaths", 24+burst), ("busy", 1), ("ticketBytes", 16), ("history", 20),
                     ("readers", 1), ("bookmarks", 1), ("hits", 1), ("tracked", 6),
                     ("released", True), ("heldAt", batch["units"][0]["scenePoint"])):
            exact(batch[k], v, "cycle "+k)
        exact(batch["pinned"][0], start+1, "wrong pin")
        counts = batch["counts"]
        allocated = 5*(burst+24) if index % 4 == 1 else 6*(burst+24)-1
        for k in ("allocated", "retired", "reclaimed"):
            exact(counts[k], allocated, "mapping "+k)
    return totals


def duration_check(rounds, elapsed, last, seconds, reused):
    check(rounds >= 32 and reused and last <= uint(elapsed) and
          (not seconds or (elapsed >= seconds*10**9 and last >= (seconds-1)*10**9)),
          "short cycle run")


def verify(root, plan=None):
    data = read(root/"plan.json")
    validate_plan(data)
    if plan is not None:
        check(json.dumps(data, sort_keys=True) == json.dumps(plan, sort_keys=True), "plan drift")
    with (root/"batches.jsonl").open(encoding="utf8") as f:
        rows = map(json.loads, f)
        meta = next(rows)
        check(uint(meta["run"]) and uint(meta["depth"]) == 2 and uint(meta["workLimit"]) == 786528
              and uint(meta["maps"]) == 3072 and uint(meta["slots"]) == 512
              and uint(meta["geometryLimit"]) == 16384 and uint(meta["ticksPerSecond"]), "wrong limits")
        progress = Progress()
        if data["rounds"]:
            rounds = last = 0
            total = Counter()
            high = Counter()
            generation = {}
            for r in rows:
                if "closed" in r:
                    break
                counts = verify_batch(meta, data, r, rounds*20, progress, rounds)
                check(last + r["t3"] <= uint(r["elapsedNs"]), "elapsed clock")
                last = r["elapsedNs"]
                _, slot, gen = r["pinned"]
                check(uint(slot) < 512 and uint(gen) > generation.get(slot, 0), "stale binding")
                generation[slot] = gen
                total.update(counts)
                for name in ("peakTiming", "peakBytes", "peakGroups", "peakEdits", "trackedBytes"):
                    high[name] = max(high[name], r[name])
                total["reused"] += uint(r["reused"])
                rounds += 1
            duration_check(rounds, r["elapsedNs"], last, data["seconds"], total["reused"])
            report = dict(run=meta["run"], rounds=rounds, units=20*rounds,
                          elapsedNs=r["elapsedNs"], totals=total, peak=high)
        else:
            warm = next(rows)
            verify_batch(meta, data, warm, 0, progress)
            batch = next(rows)
            total = verify_batch(meta, data, batch, data["warm"], progress)
            export = uint(next(rows)["exportNs"])
            r = next(rows)
            # Startup precedes the enclosing clock. Both t3 intervals and
            # final export are sequential, unlike nested t1 and t2.
            check(warm["t3"] + batch["t3"] + export <= uint(r["elapsedNs"]), "elapsed clock")
            n = data["n"]
            exact(batch["tracked"], data["track"]*n, "missing tracks")
            exact(batch["history"], n*data["sample"] if data["history"] else 0, "missing history")
            exact(batch["bookmarks"], int(data["bookmark"] and total["D"] > 0), "wrong bookmark")
            complete = total["missing"] == 0
            check(complete or data["poll"] > 2, "unexpected observation loss")
            report = dict(run=meta["run"], complete=complete, totals=total,
                          counts=batch.get("counts"), n=n, startupNs=meta["startupNs"],
                          submitNs=batch["t1"], completionNs=batch["t2"], collectNs=batch["t3"],
                          tailNs=batch["t2"]-batch["t1"], exportNs=export,
                          tracked=batch["tracked"], history=batch["history"],
                          bookmarks=batch["bookmarks"], trackedBytes=batch["trackedBytes"])
            if complete:
                report.update(ns=batch["t2"]/n, unitsPerSecond=1e9*n/batch["t2"],
                              nsPerSubmit=batch["t2"]/(2*n),
                              drawsPerSimSecond=total["draws"]*60/(n*data["sample"]))
        check(r["closed"] is True and next(rows, None) is None, "unfinished trial")
        return report


def paired(rows, blocks, key="ns"):
    # Resample entire independent blocks, never operations from a single process.
    check(len(rows) == blocks*4 and blocks >= 3, "incomplete blocks")
    check(all(r["complete"] and key in r for r in rows), "unequal observation coverage")
    check(len({r["run"] for r in rows}) == len(rows), "duplicate Run")
    groups = []
    ab, ba, raw = [], [], []
    for b in range(blocks):
        first, second, third, last = [r[key] for r in rows[4*b:4*b+4]]
        pairs = ((first, second), (last, third)) if not b % 2 else ((third, last), (second, first))
        group = []
        for direction, (a, right) in zip((ab, ba), pairs):
            check(a > 0 and right > 0, "zero denominator")
            diff = right-a
            rel = 100*diff/a
            raw.append([diff, rel])
            direction.append(rel)
            group.append(rel)
        groups.append(group)
    median = statistics.median
    rng = random.Random(1701)
    samples = sorted(median(x for pair in rng.choices(groups, k=blocks) for x in pair)
                     for _ in range(10000))
    return dict(ab=median(ab), ba=median(ba), median=median(ab+ba),
                interval=[samples[249], samples[9749]], delta=median(d for d, _ in raw),
                blockPairs=raw, drift=median(groups[-1])-median(groups[0]))


def analyse(root, group, blocks):
    rows = {}
    runs = set()
    for name, p in schedule(group, blocks):
        trial = root/name
        rec = verify(trial/"sample" if (trial/"sample").is_dir() else trial, p)
        check(rec["run"] not in runs, "duplicate study Run")
        runs.add(rec["run"])
        rows.setdefault(name.split("-")[0], []).append(rec)
    result = {key: paired(values, blocks) for key, values in rows.items()}
    noise = result["noise"]
    limit = max(abs(v) for v in noise["interval"])
    for key, r in result.items():
        lo, hi = r["interval"]
        r["resolved"] = (blocks >= 5 and key != "noise" and
                         ((lo > limit and min(r["ab"], r["ba"]) > 0) or
                          (hi < -limit and max(r["ab"], r["ba"]) < 0)))
    return dict(study=group, evidence=rows, pairs=result)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    sub = parser.add_subparsers(dest="command", required=True)
    write = sub.add_parser("plans")
    write.add_argument("root", type=Path)
    for name in ("plans", "analyse"):
        cmd = write if name == "plans" else sub.add_parser(name)
        if name == "analyse":
            cmd.add_argument("root", type=Path)
        cmd.add_argument("study", choices=list(studies()))
        cmd.add_argument("--blocks", type=int, default=5)
    soak = sub.add_parser("cycle")
    soak.add_argument("path", type=Path)
    soak.add_argument("--seconds", type=int, choices=(0, 1800, 7200), default=0)
    single = sub.add_parser("verify")
    single.add_argument("root", type=Path)
    args = parser.parse_args()
    if args.command == "verify":
        print(json.dumps(verify(args.root), indent=2))
    elif args.command == "analyse":
        print(json.dumps(analyse(args.root, args.study, args.blocks), indent=2))
    elif args.command == "cycle":
        with args.path.open("x", encoding="utf8") as file:
            json.dump(cycle(args.seconds), file, indent=2)
    else:
        args.root.mkdir(parents=True)
        for name, p in schedule(args.study, args.blocks):
            with (args.root/(name+".json")).open("x", encoding="utf8") as file:
                json.dump(p, file, indent=2)
            print(name)


if __name__ == "__main__":
    try:
        main()
    except (OSError, ValueError, KeyError, IndexError, TypeError, StopIteration) as error:
        sys.exit(f"Unqualified: {error}")
