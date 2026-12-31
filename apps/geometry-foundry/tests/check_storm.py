"""Verify a paused single-cube investigation and its fresh replay."""

import argparse
from copy import deepcopy
import json
from pathlib import Path
import shutil
import sys

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))
from compare_storm import compare, read, require


def investigate(live):
    lines = live["text"].splitlines()
    require(lines[0] == "foundry-cpu-1 60 1024 17 4096 6 8", "Unexpected pending input")
    expected = [(1, "configure cube"), (1, "burst 1"), (2, "clear"),
                (3, "configure cube"), (3, "burst 1"), (4, "configure cube"),
                (4, "rate 240"), (6, "rate 0")]
    for i, (tick, action) in enumerate(expected, 1):
        prefix = f"{tick} {i} 1 {action}"
        require(lines[i] == prefix or (action == "configure cube" and lines[i].startswith(prefix + " ")),
                f"Wrong event {i}")
    require([len(o) for o in live["objects"].values()] == [0, 1, 0, 1, 5, 9, 9], "World population")
    first = {}
    bookmarked = False
    for row in live["views"]:
        tick = row["tick"]
        first.setdefault(tick, row)
        pick = row["pick"]
        if tick == 1 and row.get("bookmark") == 1:
            require(pick and pick["id"] == 1 and pick["section"] == 0 and pick["slot"] == 0
                    and pick["generation"] == 1 and not pick["stale"], "Bookmark")
            bookmarked = True
        if tick >= 2:
            require(bookmarked and row["bookmark"] == pick["id"] == 1 and pick["death"] == 2
                    and pick["stale"] and pick["generation"] == 1, "Old selection reused")
    require(first[2]["recovery"] == first[2]["sequence"] and first[2]["drained"] == 2
            and first[2]["edits"] == [["remove", 1, 0, 1]], "First deletion")
    require(first[3]["edits"][0][:4] == ["create", 2, 0, 2], "Slot not recycled")


def rows(source):
    lines = (source / "journal.jsonl").read_text(encoding="utf-8").splitlines()
    return list(map(json.loads, lines))


def variant(source, destination, records):
    destination.mkdir(parents=True)
    for name in ("recording.txt", "recording.txt.views", "ticks.txt"):
        shutil.copyfile(source / name, destination / name)
    with (destination / "journal.jsonl").open("w", encoding="utf-8") as stream:
        for record in records:
            print(json.dumps(record), file=stream)


def rejected(directory, reason, *, hidden=False):
    try:
        read(directory, hidden=hidden)
    except ValueError as error:
        require(reason in str(error), f"Unexpected failure: {error}")
        print(directory.name, error)
        return
    raise ValueError(f"Accepted {directory}")


def controls(source, output, live):
    original = rows(source)
    silent = deepcopy(original)
    next(row for row in silent if "output" in row)["ui"] = 0
    variant(source, output / "missing-ui", silent)
    rejected(output / "missing-ui", "Output")
    pick = next(i for i, row in enumerate(original) if row.get("pick"))
    require("bookmark" not in original[pick], "Expected an unbookmarked first pick")
    first = next(i for i, row in enumerate(original) if row.get("work") == original[pick]["sequence"])
    group = next(i for i, row in enumerate(original) if row.get("tick") == 4)
    burst = next(i for i, row in enumerate(original) if row.get("work") == original[group]["sequence"])
    require(len(original[first]["items"]) == 6 and len(original[burst]["items"]) == 30,
            "Expected one cube and five cubes")
    records = deepcopy(original)
    items = records[burst]["items"]
    items[:12] = items[6:12] + items[:6]
    variant(source, output / "whole-blocks", records)
    require(read(output / "whole-blocks")["work"] == live["work"], "Whole block permutation")
    print("Whole blocks accepted at", records[burst]["work"])

    def mutate(name, reason, change):
        records = deepcopy(original)
        change(records[pick]["pick"], records[first]["items"], records[burst]["items"])
        variant(source, output / name, records)
        rejected(output / name, reason)

    def broken_block(_, single, many):
        many[3], many[9] = many[9], many[3]

    def combined(selection, single, many):
        selection["section"] = 6
        selection["vertex"][0] = 99

    def duplicate(_, single, many):
        single[1] = single[0]

    def wrong_matrix(selection, single, many):
        selection["matrix"][3][0] += 1

    mutate("reversed", "Work block order", lambda p, a, b: a.reverse())
    mutate("interleaved", "Work block order", broken_block)
    mutate("missing", "Work counts", lambda p, a, b: a.pop(0))
    mutate("duplicate", "Work block order", duplicate)
    mutate("section", "Selection section", lambda p, a, b: p.update(section=6))
    mutate("section-vertex", "Selection section", combined)
    mutate("matrix", "Selected world position", wrong_matrix)
    mutate("interval", "Selection proof", lambda p, a, b: p["proof"].pop())
    dead = deepcopy(original)
    expired = next(row["pick"] for row in dead if row.get("pick") and row["tick"] == 3)
    expired["stale"] = False
    variant(source, output / "stale", dead)
    rejected(output / "stale", "Expired selection")


def cancellation(directory, output):
    records = rows(directory)
    close = records[-1]
    require(close["closed"] and close["status"] == "cancelled"
            and close["sequence"] < records[0]["planned"], "Expected a settled cancellation")
    rejected(directory, "unfinished run")
    # A forged success flag must not make the missing paused tail disappear.
    close["status"] = "complete"
    variant(directory, output / "status", records)
    rejected(output / "status", "publication count")
    records[0]["planned"] = close["sequence"]
    variant(directory, output / "count", records)
    rejected(output / "count", "schedule")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("source", type=Path)
    parser.add_argument("target", type=Path)
    parser.add_argument("--controls", type=Path)
    parser.add_argument("--hidden", type=Path, help="Automatic Storm replay without controls")
    parser.add_argument("--cancelled", type=Path, action="append", default=[])
    args = parser.parse_args()
    live = read(args.source)
    investigate(live)
    print(compare(live, read(args.target)))
    if args.hidden:
        print(compare(live, read(args.hidden, hidden=True)))
        rejected(args.target, "Unexpected controls setting", hidden=True)
        rejected(args.hidden, "Unexpected controls setting")
        if args.controls:
            forged = rows(args.hidden)
            next(row for row in forged if "output" in row)["ui"] = 1
            variant(args.hidden, args.controls / "unexpected-ui", forged)
            rejected(args.controls / "unexpected-ui", "Output", hidden=True)
    if args.cancelled and not args.controls:
        parser.error("Supply a new --controls directory for cancellation checks")
    if args.controls:
        controls(args.source, args.controls, live)
        for index, path in enumerate(args.cancelled):
            cancellation(path, args.controls / f"cancel-{index}")
