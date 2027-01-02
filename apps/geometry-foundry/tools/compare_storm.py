"""Compare completed Geometry Foundry recordings, including pressure replay."""

import argparse
from collections import Counter
import hashlib
from itertools import zip_longest
import json
import math
from pathlib import Path


SHAPES = ("plane", "cube", "sphere", "cylinder", "torus")
# Triangle counts for the fixed procedural palette, in local section order.
TRIANGLES = ((2,), (2,) * 6, (2 * 32 * 15,), (64, 32, 32), (2 * 48 * 20,))


def require(ok, message):
    if not ok:
        raise ValueError(message)


def check_pick(view, history, active, objects, deaths):
    pick = view["pick"]
    if pick is None:
        return
    number = pick["id"]
    first, binding = history[number]
    _, _, slot, generation, mesh, mesh_gen, material, shape = binding
    section = pick["section"]
    sizes = TRIANGLES[shape]
    require(type(section) is int and 0 <= section < len(sizes), "Selection section")
    key = objects[pick["picked"]][number].split()
    require([pick["first"], pick["slot"], pick["generation"]] == [first, slot, generation]
            and pick["candidate"] == list(map(int, key[5].split("/")))
            and pick["birth"] == int(key[7]), "Selection history")
    if number in active:
        proof = pick["proof"]
        require(not pick["stale"] and "death" not in pick and
                proof[:2] == [view["sequence"], view["revision"]] and
                proof[3:7] == [mesh, mesh_gen, material, 1] and
                proof[7:] == [sum(sizes[:section]), sizes[section]], "Selection proof")
    else:
        require(pick["stale"] and "proof" not in pick and pick["death"] == deaths[number],
                "Expired selection")


def consume(row, view, expected):
    require(row["point"] == view["point"] and row["work"] == view["sequence"], "Work producer")
    sizes = sum(len(info[3]) for info in expected.values())
    require(row["tested"] == row["passed"] == view["live"] and
            row["requested"] == row["effective"] == row["consumed"] == len(row["items"])
            == sizes and row["invalid"] == row["dropped"] == row["overflow"] == 0,
            "Work counts")
    items = row["items"]
    chosen = selected(view)
    hits = 0
    maps = set()
    cursor = 0
    # Append reserves one contiguous block per instance. Validate the original
    # indices before comparing permutations of whole, untruncated blocks.
    while cursor < len(items):
        instance = tuple(items[cursor][:2])
        require(instance in expected, "Repeated or unknown Work instance")
        mesh, generation, material, sections = expected.pop(instance)
        block = items[cursor:cursor + len(sections)]
        require(len(block) == len(sections), "Incomplete Work block")
        for section, item in enumerate(block):
            require(tuple(item[:2]) == instance and type(item[2]) is int and item[2] == section,
                    f"Work block order at index {cursor + section}")
            require(item[4:8] == [mesh, generation, material, 1] and item[10] == 1
                    and item[8:10] == [sum(sections[:section]), sections[section]]
                    and 0 <= item[3] < row["capacity"] and item[3] not in maps
                    and len(item) == 14 and all(map(math.isfinite, item[11:])), "Work binding")
            maps.add(item[3])
            if item[:3] == chosen:
                hits += 1
                check_position(view["pick"], item)
        cursor += len(block)
    require(not expected, "Missing Work instance")
    require(hits == int(chosen is not None), "Selected consumption count")
    items.sort()


def check_position(pick, item):
    require(item[3:10] == pick["proof"][2:], "Selected section")
    point = pick["vertex"] + [1]
    columns = pick["matrix"]
    require(len(point) == len(columns) == 4 and all(map(math.isfinite, point)) and
            all(len(c) == 4 and all(map(math.isfinite, c)) for c in columns) and
            [c[3] for c in columns] == [0, 0, 0, 1], "Selected transform")
    for i in range(3):
        position = sum(c[i] * x for c, x in zip(columns, point))
        require(math.isclose(position, item[11 + i], rel_tol=1e-5, abs_tol=1e-5),
                "Selected world position")


def selected(view):
    pick = view["pick"]
    if pick and not pick["stale"]:
        return [pick["slot"], pick["generation"], pick["section"]]
    return None


def read(directory, *, hidden=False):
    text = (directory / "recording.txt").read_text(encoding="utf-8")
    header, *events = text.splitlines()
    version, _, capacity, _, _, end, count = header.split()
    require(version == "foundry-cpu-1" and int(count) == len(events), "Recording history")
    checkpoints = (directory / "ticks.txt").read_text(encoding="utf-8").splitlines()
    objects, deaths = {}, {}
    for line in checkpoints:
        parts = line.split()
        tick = int(parts[1])
        if parts[2] == "event":
            require(tick == len(objects), "Checkpoint order")
            objects[tick] = {}
        elif parts[2] == "object":
            objects[tick][int(parts[3])] = line
        elif parts[2] == "death":
            deaths[int(parts[3])] = tick
    require(len(objects) == int(end) + 1, "Incomplete checkpoints")
    rows = (directory / "journal.jsonl").read_text(encoding="utf-8").splitlines()
    meta, *records, close = map(json.loads, rows)
    require(meta["capacity"] == int(capacity) and meta["run"], "Start")
    require(meta.get("hideControls", False) is hidden, "Unexpected controls setting")
    if "pressure" in meta:
        require(meta["pressure"].get("version") in (1, 2), "Unknown pressure version")
    if hidden and meta.get("pressure", {}).get("version") != 2:
        require(meta.get("mode") in ("perTick", "scheduled") and
                not {"pressure", "frustum", "study"}.intersection(meta), "Expected a Storm replay")
    if "pressure" in meta or "frustum" in meta:
        require(not ("pressure" in meta and "frustum" in meta), "Conflicting experiments")
        if "frustum" in meta:
            from frustum_window import verify_history, verify_schedule
            views, work = verify_history(meta, records, close, text, objects)
        else:
            from pressure_window import verify_history, verify_schedule
            views, work = verify_history(meta, records, close, text, objects, directory)
        check_schedule(directory, meta, close, views, text, int(end), f'run {meta["run"]}')
        verify_schedule(meta, views, json.loads((directory / "recording.txt.views").read_bytes()))
        return dict(meta, text=text, objects=objects, steps=checkpoints, views=views, work=work)
    views, work, outputs = [], {}, {}
    history, active, generations = {}, {}, {}
    tick = point = 0
    at = f'run {meta["run"]}'
    try:
        for row in records:
            if "sequence" in row:
                seq = len(views) + 1
                at = f'run {meta["run"]} scene {row["scene"]} sequence {seq} T{row["tick"]}'
                require(row["sequence"] == seq and len(outputs) == seq - 1 and
                        row["point"] > point and tick <= row["tick"] and
                        (not views or row["scene"] == views[0]["scene"]), "Publication")
                views.append(row)
                tick, point = row["tick"], row["point"]
                for edit in row["edits"]:
                    op, number = edit[:2]
                    if op == "remove":
                        require(active.pop(number)[2:4] == edit[2:4] and deaths[number] <= tick,
                                "Removal")
                    elif op == "create":
                        slot, generation, mesh, mesh_gen, material, shape = edit[2:]
                        require(type(shape) is int and 0 <= shape < len(SHAPES) and
                                number not in history and generation > generations.get(slot, 0)
                                and mesh == material * len(SHAPES) + shape and mesh_gen == 1,
                                "Admission")
                        generations[slot] = generation
                        active[number] = edit
                        history[number] = (seq, edit)
                    else:
                        require(op == "update" and number in active, "Update")
                require(active.keys() == objects[tick].keys() and len(active) == row["live"] ==
                        len({e[2] for e in active.values()}), "Active set")
                expected = {}
                for number, binding in active.items():
                    _, _, slot, generation, mesh, mesh_gen, material, shape = binding
                    require(f" shape {SHAPES[shape]} material {material} " in objects[tick][number],
                            "CPU binding")
                    expected[slot, generation] = mesh, mesh_gen, material, TRIANGLES[shape]
                require(sum(len(info[3]) for info in expected.values()) == row["draws"] and
                        ("counts" not in row or row["counts"]["failed"] == 0) and
                        row["workStatus"] == int(meta["observe"] and bool(active)), "Coverage")
                check_pick(row, history, active, objects, deaths)
            elif "output" in row:
                ui = row["ui"]
                require(row["output"] == len(views) == len(outputs) + 1 and row["producer"] == point
                        and row["point"] > point and type(ui) is int and (ui == 0 if hidden else ui > 0)
                        and row["present"] == 0, "Output")
                point = row["point"]
                outputs[row["output"]] = row
            elif "work" in row:
                seq = row["work"]
                require(seq in outputs and seq == len(views) and seq not in work
                        and views[-1]["workStatus"] == 1, "Delivery order")
                consume(row, views[-1], expected)
                work[seq] = row
            else:
                require(row.get("after") == len(views) and row["reclaimed"] > 0, "Unknown record")
        require(close["closed"] and close["sequence"] == len(views) == len(outputs) and
                close["tick"] == tick == int(end), "Incomplete run")
        for row in views:
            require(not row["workStatus"] or row["sequence"] in work,
                    f'Missing work at sequence {row["sequence"]}')
    except (ValueError, KeyError, IndexError) as exc:
        raise ValueError(f"{at}: {exc}") from exc
    check_schedule(directory, meta, close, views, text, int(end), at)
    return dict(meta, text=text, objects=objects, steps=checkpoints, views=views, work=work)


def check_targets(schedule, views, at):
    from check_pressure import expect, uint
    for i, v in enumerate(views, 1):
        uint(v["tick"], f"{at} tick {i}", 64)
        size = v["extent"]
        require(type(size) is list and len(size) == 2 and all(uint(x, "dimension") for x in size),
                f"{at}: viewport {i}")
    expect(schedule["ticks"], [v["tick"] for v in views], at+" schedule ticks")
    expect(schedule["extents"], [v["extent"] for v in views], at+" schedule extents")


def check_schedule(directory, meta, close, views, text, end, at):
    sidecar = directory / "recording.txt.views"
    mode = meta.get("mode")
    if mode is None:
        # Original live packages carry the complete plan. A legacy replay
        # without it does not establish how many paused views were requested.
        require("status" not in close and sidecar.is_file(), f"{at}: missing original plan")
    else:
        require(close.get("status") == "complete", f"{at}: unfinished run")
    if mode in ("scheduled", "perTick"):
        require(type(meta.get("planned")) is int, f"{at}: publication count")
    if mode == "perTick":
        require(not sidecar.exists() and meta.get("planned") == end + 1 == len(views)
                and all(type(v["tick"]) is int and v["tick"] == i for i, v in enumerate(views)),
                f"{at}: per-tick schedule")
        for v in views:
            size = v["extent"]
            require(type(size) is list and len(size) == 2 and
                    all(type(x) is int and 0 < x < 2**32 for x in size), f"{at}: viewport")
        return
    require(mode in (None, "live", "scheduled") and sidecar.is_file(), f"{at}: missing schedule")
    raw = sidecar.read_bytes()
    if mode == "scheduled":
        require(hashlib.sha256(raw).hexdigest() == meta.get("scheduleSha256"),
                f"{at}: schedule identity")
        require(meta.get("planned") == len(views), f"{at}: publication count")
    schedule = json.loads(raw)
    require(schedule["recording"] == text, f"{at}: schedule")
    check_targets(schedule, views, at)


def compare(left, right, allow_disabled=False, prefix=None):
    runs = f'{left["run"]} vs {right["run"]}'
    require(left["run"] != right["run"], "Same run")
    observe = left["observe"] and right["observe"]
    require(observe or allow_disabled, "Work disabled")
    for field in ("text", "steps"):
        a, b = left[field], right[field]
        if field == "text":
            a, b = a.splitlines(), b.splitlines()
        for line, (x, y) in enumerate(zip_longest(a, b), 1):
            require(x == y, f"{runs} {field} line {line}: {x} vs {y}")
    pressure = "pressure" in left
    spatial = "frustum" in left
    require(left.get("frustum") == right.get("frustum"), f"{runs} spatial experiment")
    require(pressure == ("pressure" in right), f"{runs} experiment")
    if pressure:
        for key in ("budget", "maps", "version"):
            require(left["pressure"][key] == right["pressure"][key], f"{runs} pressure {key}")
    coverage = Counter()
    if pressure:
        from pressure_window import compare_view, verify_schedule
    if spatial:
        from frustum_window import compare_view, verify_schedule
    views = left["views"]
    if prefix is not None:
        schedule = json.loads(prefix.read_text(encoding="utf-8"))
        length = len(schedule["ticks"])
        require(0 < length <= len(views), f"{runs} invalid prefix")
        views = views[:length]
        if pressure or spatial:
            verify_schedule(left, views, schedule)
        require(schedule["recording"] == left["text"], f"{runs} foreign prefix")
        check_targets(schedule, views, runs+" prefix")
    for seq, (a, b) in enumerate(zip_longest(views, right["views"]), 1):
        require(a and b, f"{runs} missing sequence {seq}")
        at = f'{runs} scenes {a["scene"]}/{b["scene"]} sequence {seq} T{a["tick"]}/{b["tick"]}'
        if spatial:
            x, y = a["frustum"]["plan"], b["frustum"]["plan"]
            for key in sorted(x):
                require(x[key] == y[key], f"{at}: plan.{key} {x[key]} vs {y[key]}")
        for key in ("tick", "extent", "revision", "live", "peak", "edits", "tables", "upload",
                    "draws", "lastEmission", "drained", "recovery"):
            if key == "draws" and pressure and left["pressure"].get("path") != right["pressure"].get("path"):
                continue  # Direct and Mesh have separate, already verified draw contracts.
            require(a.get(key) == b.get(key), f"{at}: {key}")
        if pressure or spatial:
            coverage[compare_view(a, b, left, right, observe, at)] += 1
        elif observe and a["live"]:
            for key in ("capacity", "tested", "passed", "requested", "effective", "items"):
                require(left["work"][seq][key] == right["work"][seq][key], f"{at}: Work {key}")
    if pressure or spatial:
        if pressure:
            runs += " " + " vs ".join(
                f'{h.get("target", "window")}/{h.get("path", "legacy Direct")}'
                for h in (left["pressure"], right["pressure"]))
        return f'{runs}: {len(views)} publications, Work coverage {dict(coverage)}'
    return f'{runs}: {len(views)} publications, Work {"matched" if observe else "omitted"}'


if __name__ == "__main__":
    import sys
    sys.path.insert(0, str(Path(__file__).resolve().parent))
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("left", type=Path)
    parser.add_argument("right", type=Path)
    parser.add_argument("--allow-disabled", action="store_true")
    parser.add_argument("--hidden-left", action="store_true", help="Left replay has no UI")
    parser.add_argument("--hidden-right", action="store_true", help="Right Storm replay used --hide-controls")
    parser.add_argument("--prefix", type=Path, help="Saved .views before extra paused frames at the same tick")
    args = parser.parse_args()
    print(compare(read(args.left, hidden=args.hidden_left), read(args.right, hidden=args.hidden_right), args.allow_disabled, args.prefix))
