"""Check a window sweep, replay and budget controls. Mutate copies offline only."""

import argparse
from copy import deepcopy
from pathlib import Path
import sys

sys.path.insert(0, str(Path(__file__).resolve().parent))
from check_storm import compare, read, rejected, require, rows, variant


def check_pairs(run, budget):
    require(run["pressure"]["budget"] == budget and run["observe"], "pair configuration")
    found = set()
    for i, row in enumerate(run["views"]):
        plan = row["pressure"]["plan"]
        if not plan["defer"]:
            continue
        c = plan["capacity"]
        states = run["views"][i:i+3]
        missing = budget == 1824 and c == 12
        require([v["workStatus"] for v in states] == [1, 2 if missing else 1, 1], "pair recovery")
        require(all(v["pressure"]["plan"]["mode"] == 2 for v in states), "Detailed recovery")
        for v in states:
            if v["workStatus"] == 1:
                result = run["work"][v["sequence"]]
                require(result["detailed"] and result["statistics"]["effective"] == c and
                        len(result["checks"]) == c and all(check["status"] == 1
                        for check in result["checks"]), "recovery consumption")
        require(all(v["pressure"]["plan"]["capacity"] == c and
                    not v["pressure"]["plan"]["uneven"] for v in states), "changed pair")
        require([v["pressure"]["outstanding"] for v in states] ==
                [0, {6: 912, 12: 1584}[c], 0], "budget bytes")
        found.add(c)
    require(found == {6, 12}, "need both pair sizes")


def sweep(run):
    check_pairs(run, 1824)
    views = run["views"]
    plans = [v["pressure"]["plan"] for v in views]
    capacities = [p["capacity"] for p in plans]
    require(any(capacities[i:i+8] == [0, 1, 5, 6, 7, 8, 11, 12] and
                all(p["mode"] == 2 and not p["uneven"] for p in plans[i:i+8])
                for i in range(len(views))), "missing Detailed sweep")
    require(any(p.get("rejected") == 13 for p in plans), "no over-limit input")
    require({p["mode"] for p in plans} == {0, 1, 2}, "missing inspection modes")
    require(any(v["pressure"]["proof"] is None and v["pressure"]["plan"]["uneven"]
                for v in views), "missing expiry")
    require(any(v["pressure"]["proof"] and v["pressure"]["proof"]["geometry"] == [1, 1]
                and v["pressure"]["proof"]["range"] == [8, 4] for v in views), "merged face")
    require(any(v["revision"] >= 8 and v["pressure"]["proof"] is None for v in views),
            "old mesh restored without expiring follow")


def controls(live, source, root):
    changed = deepcopy(live)
    index = next(i for i, v in enumerate(changed["views"]) if v["pressure"]["plan"]["defer"])+2
    recovery = changed["views"][index]
    result = changed["work"][recovery["sequence"]]
    result["checks"] = []
    for mode, reason in ((2, "recovery consumption"), (1, "Detailed recovery")):
        recovery["pressure"]["plan"]["mode"] = mode
        if mode == 1:
            result["detailed"] = False
            for key in ("checks", "fixed", "list"):
                result.pop(key)
        try:
            check_pairs(changed, 1824)
        except ValueError as error:
            require(reason in str(error), "Unexpected recovery diagnostic")
            print("rejected", reason)
        else:
            raise ValueError("Accepted missing Detailed recovery")
    check_pairs(live, 1824)
    original = rows(source)
    first = next(i for i, r in enumerate(original) if r.get("work") == 1)
    view = next(i for i, r in enumerate(original) if r.get("sequence") == 1)
    full = next(r["result"] for r in original if "work" in r and
                r["result"]["statistics"]["effective"] == 12)
    # Same frozen scene, before any rebind. Synthetic cards only. The full
    # observation never supplies evidence for an actual truncated publication.
    require(full["publication"][2] == original[first]["result"]["publication"][2], "mesh revision")
    cards = {c["map"]: (item, c) for item, c in zip(full["list"], full["checks"])}

    def write_order(label, order):
        data = deepcopy(original)
        row = data[first]
        row["result"]["list"] = [cards[i][0] for i in order]
        row["result"]["checks"] = [cards[i][1] for i in order]
        row["selected"] = order.index(7) if 7 in order else None
        variant(source, root / label, data)
        return root / label

    for name, order in (("a", range(8)), ("b", [6, 7, 8, 9, 10, 11, 0, 1])):
        print(name, compare(live, read(write_order(name, order))))
    rejected(write_order("splice", [0, 1, 2, 3, 6, 7, 8, 9]), "list[4]")
    rejected(write_order("skip", [0, 1, 2, 3, 4, 5, 6, 8]), "list[7]")
    data = deepcopy(original)
    hit = data[first]["selected"]
    data[first]["result"]["checks"][hit]["material"] = [0, 1]
    variant(source, root / "old-default", data)
    rejected(root / "old-default", f"checks[{hit}] attributes.material")
    for label, value in (("geometry", [1, 1]), ("material", [3, 1]), ("indices", [7, 6, 5]),
                         ("world", [0]*4), ("map", 12), ("instance", [1, 99])):
        data = deepcopy(original)
        data[first]["result"]["checks"][0][label] = value
        variant(source, root / label, data)
        rejected(root / label, "checks[0]")
    for label, reason in (("missing", "outstanding groups"), ("delayed", "delivery age"),
                          ("position", "selected list position"), ("rebound", "expired binding"),
                          ("gap", "Work admission"), ("proof", "published inputs"),
                          ("failure", "failed Work"), ("budget", "required bytes")):
        data = deepcopy(original)
        if label == "missing":
            data.pop(first)
        elif label == "delayed":
            next(r for r in data if "work" in r and r["after"] > r["work"])["after"] -= 1
        elif label == "position":
            data[first]["selected"] += 1
        elif label == "rebound":
            expired = next(r["pressure"] for r in data if "pressure" in r and
                           r["pressure"].get("proof", False) is None)
            expired["proof"] = data[view]["pressure"]["proof"]
        elif label == "gap":
            next(r for r in data if r.get("workStatus") == 2)["workStatus"] = 1
        elif label == "proof":
            data[view]["pressure"]["proof"]["matrix"][0] ^= 1
        elif label == "failure":
            data[first]["result"]["failure"] = "synthetic read failure"
        else:
            data[view]["pressure"]["required"] += 1
        variant(source, root / label, data)
        rejected(root / label, reason)
    print("restored", compare(live, read(source)))


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    for name in ("live", "repeat", "disabled", "complete"):
        parser.add_argument(name, type=Path)
    parser.add_argument("--controls", type=Path)
    args = parser.parse_args()
    live = read(args.live)
    sweep(live)
    check_pairs(read(args.complete), 3168)
    print(compare(live, read(args.repeat)))
    disabled = read(args.disabled)
    require(not disabled["observe"] and not disabled["work"], "disabled Work delivery")
    print(compare(live, disabled, allow_disabled=True))
    if args.controls:
        controls(live, args.repeat, args.controls)
