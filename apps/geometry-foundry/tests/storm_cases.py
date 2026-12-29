"""Produce small fixed-history Storm runs. Validate exported records without a GPU."""

import json
from pathlib import Path
import sys


POPULATION = 4
PEAK = 32
END = 8
CASES = {"still": (0, 0), "one": (1, 0), "moving": (4, 0),
         "none": (4, 0), "half": (4, 2), "all": (4, 4), "peak": (1, 0)}


def recipe(name):
    moving, replace = CASES[name]
    events = []

    def emit(tick, emitter, count, speed, x, lifetime=0):
        if not count:
            return
        events.append((tick, emitter, f"configure cube 0 {lifetime} 1 0.5 0 {x} 2 0 {speed} 0 0 0 0 0"))
        events.append((tick, emitter, f"burst {count}"))

    # The moving and static cohorts have identical bounds at birth. Preserve
    # emitter and allocation history across all sweep and replacement cases.
    for i in range(POPULATION):
        emit(1, i + 1, 1, int(i < moving), i * 2 - 3)
    # Reserve four extra slots, then drain them before measuring churn.
    if name in ("none", "half", "all"):
        emit(1, POPULATION + 1, POPULATION, 0, 0, lifetime=1)
    if name == "peak":
        emit(3, POPULATION + 1, PEAK - POPULATION, 0, 0, lifetime=2)
    for i in range(replace):
        events.append((4, i + 1, "clear"))
        events.append((4, i + 1, "burst 1"))
    lines = [f"foundry-cpu-1 60 64 17 128 {END} {len(events)}"]
    lines.extend(f"{tick} {serial} {emitter} {action}"
                 for serial, (tick, emitter, action) in enumerate(events, 1))
    return "\n".join(lines) + "\n"


def require(condition, message):
    if not condition:
        raise ValueError(message)


def check(root):
    sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))
    from compare_storm import read

    samples = {}
    for name, (moving, replace) in CASES.items():
        run = read(root / name / "record")
        require(run["text"] == recipe(name), f"{name}: different input")
        samples[name] = run
        for tick in range(1, END + 1):
            view, work = run["views"][tick], run["work"][tick + 1]
            expected = PEAK if name == "peak" and tick in (3, 4) else POPULATION
            slots = PEAK if name == "peak" and tick >= 3 else POPULATION
            churn = name in ("none", "half", "all")
            if churn:
                slots = POPULATION * 2
                if tick == 1:
                    expected = slots
            counts = view["counts"]
            require(view["tick"] == tick and view["live"] == expected and
                    view["draws"] == work["consumed"] == expected * 6 and
                    counts["mapSections"] == expected * 6 and
                    counts["mapSlots"] == counts["rasterSlots"] == slots and
                    work["capacity"] == 64 * 2 * 6, f"{name} T{tick}: population or scan")
            births = deaths = 0
            if tick == 1:
                births = expected
            elif churn and tick == 2:
                deaths = POPULATION
            elif name == "peak" and tick == 3:
                births = PEAK - POPULATION
            elif name == "peak" and tick == 5:
                deaths = PEAK - POPULATION
            elif tick == 4:
                births = deaths = replace
            updates = 0 if tick == 1 else moving - (replace if tick == 4 else 0)
            instances = births + deaths + updates
            require(view["tables"] == [instances, 0, 0, births * 6] and
                    view["upload"] == 112 * instances + 192 * births and
                    counts["dirty"] == instances and counts["allocated"] == 6 * births and
                    counts["retired"] == 6 * deaths and counts["failed"] == 0 and
                    len(view["edits"]) == instances, f"{name} T{tick}: edits or upload")
            if name == "peak" and tick >= 5:
                require(view["drained"] == 5 and view["recovery"] == 6 and view["peak"] == PEAK
                        and view["lastEmission"] == 3, "Missing first recovery view")
                base = samples["one"]
                require(work["items"] == base["work"][tick + 1]["items"] and
                        run["objects"][tick] == base["objects"][tick], "Different survivors")
            if tick in (4, 5, 6):
                print(json.dumps({"case": name, "tick": tick, "sequence": view["sequence"],
                                  "run": run["run"], "prepareUs": view["prepareUs"],
                                  "editUs": view["editUs"], "upload": view["upload"],
                                  "counts": counts}, sort_keys=True))
    require(len({sample["run"] for sample in samples.values()}) == len(CASES), "Reused run")


if __name__ == "__main__":
    action, directory = sys.argv[1:]
    root = Path(directory)
    if action == "write":
        root.mkdir(parents=True)
        for label in CASES:
            (root / f"{label}.txt").write_text(recipe(label), encoding="ascii")
    elif action == "check":
        check(root)
    else:
        raise SystemExit("Use write <new directory> or check <run directory>")
