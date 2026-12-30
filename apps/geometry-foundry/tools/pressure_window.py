"""Independent reader for the frozen Two Cubes window. Never infer a reservation past E."""

from check_pressure import (CASES, INDICES, array, bits, check, expect, positions, transform,
                            uint, verify_result)


def source(scene, case):
    red = [scene, 0, 1]
    green = [scene, 1, 1]
    meshes, edits = [], []
    for slot, side in enumerate((1, .75)):
        sections = [[2*i, 2, red] for i in range(6)]
        if slot:
            sections[4:] = [[8, 4, red]]
        meshes.append(dict(positions=positions(side), indices=INDICES, sections=sections))
        edits.append(dict(id=[scene, slot, 1], geometry=[scene, case.mesh(slot), 1],
                          transform=transform(slot, case), override=green if slot else None))
    return meshes, edits


def validate_plan(plan, n, last):
    shape = {"capacity", "mode", "object", "section", "follow", "uneven", "defer"}
    if "rejected" in plan:
        shape.add("rejected")
        value = plan["rejected"]
        check(type(value) is int and -2**31 <= value < 2**31 and not 0 <= value <= 12 and
              plan["capacity"] == last.get("capacity", 8), "capacity rejection")
    check(plan.keys() == shape and uint(plan["capacity"], "C") <= 12 and
          uint(plan["mode"], "inspection") <= 2 and type(plan["uneven"]) is bool and
          type(plan["defer"]) is bool and uint(plan["object"], "object") in (1, 2) and
          uint(plan["section"], "section") < 6, "invalid pressure plan")
    if plan["defer"]:
        check(not last.get("defer") and plan["mode"] == 2, "invalid deferred poll")
    if last.get("defer"):
        check("rejected" not in plan and "rejected" not in last and
              all(plan[k] == last[k] for k in shape - {"defer", "rejected"}), "pair inputs")
    if uint(plan["follow"], "follow", 64) == n:
        check(not (plan["object"] == 2 and plan["uneven"] and plan["section"] == 5),
              "section outside mesh")
    else:
        check(last and all(plan[k] == last[k] for k in ("follow", "section", "object")),
              "selection history")


def section(data, row, first):
    info = row["pressure"]
    plan = info["plan"]
    slot, face = plan["object"]-1, plan["section"]
    edit = data["edits"][slot]
    geometry = edit["geometry"][1:]
    mesh = data["meshes"][geometry[0]]
    if plan["follow"] < first[slot]:
        expect(info["proof"], None, "expired binding")
        return
    start, count, default = mesh["sections"][face]
    override = slot == 1 and face == 1
    indices = mesh["indices"][3*start:3*start+3]
    expect(info["proof"], dict(sequence=row["sequence"], revision=row["revision"],
           instance=[slot, 1], section=face, geometry=geometry, default=default[1:],
           material=[int(override), 1], override=[1, 1] if override else None,
           map=6*slot+face, range=[start, count], indices=indices, vertex=mesh["positions"][indices[0]],
           matrix=edit["transform"], color=bits(0, 1, 0, 1) if override else bits(1, 0, 0, 1)),
           "published inputs")


def verify_history(meta, records, close, text, objects):
    header = meta["pressure"]
    budget = uint(header["budget"], "budget")
    expect(header, dict(version=1, maps=12, budget=budget), "pressure header")
    expect(meta["capacity"], 2, "object capacity")
    check(budget in (1824, 3168) and type(meta["observe"]) is bool and
          uint(meta["run"], "run", 64) and meta["mode"] in ("live", "scheduled"), "pressure run")
    # Canonical simulation prefix. The writer saves doubles with max_digits10.
    lines = ["foundry-cpu-1 120 2 0 2 1 4"]
    for i, x in enumerate(("-0.625", "0.625")):
        lines.extend([f"1 {2*i+1} 0 configure cube 0 0 0.5 0.25 0 {x} 0.26000000000000001 0 0 0 0 0 0 0",
                      f"1 {2*i+2} 0 burst 1"])
    expect(text.splitlines(), lines, "Two Cubes events")
    check(objects[0] == {} and set(objects[1]) == {1, 2} and all(
        f"object {i} key 0/{i}/0 born 1 config {i*2-1} shape cube material 0" in objects[1][i]
        for i in (1, 2)), "frozen candidates")
    views, work, pending = [], {}, {}
    point = output = 0
    scene = None
    first = [1, 1]
    revision = 6  # two materials, two immutable meshes, two admissions
    last = {}
    n = 0
    at = "start"
    try:
        for row in records:
            if "sequence" in row:
                n += 1
                at = f"sequence {n}"
                check(output == n-1, "missing output")
                info = row["pressure"]
                plan = info["plan"]
                if "terminalPanel" in row:
                    expect(row["terminalPanel"], True, "terminal panel")
                    check(meta["mode"] == "scheduled" and n == meta["planned"] == close["sequence"],
                          "terminal publication")
                validate_plan(plan, n, last)
                if scene is None:
                    scene = uint(row["scene"], "scene", 64)
                    check(scene > 0, "null scene")
                for key, value in dict(sequence=n, scene=scene, tick=1, live=2, peak=2, pick=None).items():
                    expect(row[key], value, key)
                check(uint(row["point"], "point", 64) > point and
                      len(array(row["extent"], "extent")) == 2 and
                      all(uint(v, "extent") for v in row["extent"]), "scene view")
                point = row["point"]
                case = CASES["uneven" if plan["uneven"] else "two-cubes"]
                edits = [["create", i+1, i, 1, 0, 1, 0, 1] for i in range(2)] if n == 1 else []
                if plan["uneven"] != last.get("uneven", False):
                    first[1] = n
                    edits.append(["rebind", 2, int(plan["uneven"]), 1])
                    revision += 1
                expect(row["edits"], edits, "scene edits")
                expect(row["revision"], revision, "revision")
                expect(row["draws"], case.demand, "direct draws")
                if "counts" in row:
                    expect(row["counts"]["failed"], 0, "failed edits")
                meshes, inputs = source(scene, case)
                data = dict(run=meta["run"], scene=scene, meshes=meshes, edits=inputs)
                expect(info["bindings"], [dict(object=i+1, first=first[i], instance=e["id"][1:],
                       geometry=e["geometry"][1:], matrix=e["transform"]) for i, e in enumerate(inputs)],
                       "binding intervals")
                section(data, row, first)
                mode = plan["mode"] if meta["observe"] else 0
                required = (48 + 16*12 + 112*plan["capacity"]) if mode == 2 else (48 if mode else 0)
                held = sum(v[0]["pressure"]["required"] for v in pending.values())
                check(len(pending) == int(bool(last.get("defer") and meta["observe"])),
                      "outstanding groups")
                expect(info["required"], required, "required bytes")
                expect(info["outstanding"], held, "outstanding bytes")
                status = 0 if not mode else 2 if held+required > budget else 1
                expect(row["workStatus"], status, "Work admission")
                if status == 1:
                    pending[n] = row, data, case
                last = plan
                views.append(row)
            elif "output" in row:
                expect(row["output"], n, "output sequence")
                expect(row["producer"], point, "output producer")
                expect(row["present"], 0, "presentation")
                check(n == output+1 and uint(row["point"], "output point", 64) > point
                      and uint(row["ui"], "UI") > 0, "output coverage")
                output, point = n, row["point"]
            elif "work" in row:
                seq = uint(row["work"], "Work origin", 64)
                at = f"sequence {seq} delivered after {n}"
                terminal = views[-1].get("terminalPanel", False) and views[-1]["workStatus"] == 1
                check(pending and seq == next(iter(pending)) and
                      output == n-int(terminal) and (not terminal or not row["closing"]),
                      "delivery order")
                view, data, case = pending.pop(seq)
                plan = view["pressure"]["plan"]
                expect(row["after"], n, "delivery age")
                check(type(row["closing"]) is bool and (not row["closing"] or n == close["sequence"]), "drain phase")
                check(n == min(close["sequence"], seq+int(plan["defer"])), "poll cadence")
                result = row["result"]
                check("failure" not in result, f"failed Work: {result.get('failure')}")
                prefix = verify_result(data, dict(view, result=result), plan["capacity"],
                                       plan["mode"] == 2, case)
                if prefix is not None:
                    proof = view["pressure"]["proof"]
                    chosen = [plan["object"]-1, plan["section"], 1, 1]
                    index = prefix.index(chosen) if proof and chosen in prefix else None
                    expect(row["selected"], index, "selected list position")
                else:
                    expect(row["selected"], None, "Statistics position")
                work[seq] = result
            else:
                expect(row["after"], n, "retirement")
                check(uint(row["reclaimed"], "reclaimed", 64), "empty retirement")
        check(n and n == output and not pending, f"missing output or Work {list(pending)}")
        expect(close["closed"], True, "close")
        expect(close["sequence"], n, "view count")
        expect(close["tick"], 1, "last tick")
    except (ValueError, KeyError, IndexError, TypeError) as error:
        raise ValueError(f'run {meta["run"]} scene {scene} {at}: {error}') from error
    return views, work


def verify_schedule(meta, views, schedule):
    check("frustum" not in schedule, "mixed experiments")
    expected = dict(version=1, budget=meta["pressure"]["budget"],
                    frames=[v["pressure"]["plan"] for v in views])
    expect(schedule["pressure"], expected, "Work schedule")


def compare_view(a, b, left, right, observe, at):
    for key in ("plan", "bindings", "proof"):
        expect(a["pressure"][key], b["pressure"][key], at+" "+key)
    if not observe:
        return "disabled"
    expect(a["workStatus"], b["workStatus"], at+" admission")
    if a["workStatus"] != 1:
        return "budget-full" if a["workStatus"] else "off"
    x, y = (side["work"][a["sequence"]] for side in (left, right))
    expect(x["statistics"], y["statistics"], at+" counts")
    if not x["detailed"]:
        return "statistics"
    # Each Run has already passed original-order and same-position checks.
    # Only an untruncated list promises the same logical members.
    if not x["statistics"]["dropped"]:
        expect(sorted(x["list"]), sorted(y["list"]), at+" full membership")
    return "different legal prefix" if x["list"] != y["list"] else "same prefix"
