"""Read a locked experiment using original publications, never the observer camera."""

import argparse
import json
import math
from collections import Counter
from pathlib import Path
import sys

sys.path.insert(0, str(Path(__file__).resolve().parent))
from check_pressure import INDICES, array, bits, check, expect, floats, positions, uint
from frustum_reference import LENGTHS, MAPS, eight, read_sections


def f32(n):
    return floats(bits(n))[0]


def parameters(p):
    ranges = dict(recipe=(0, 3), plane=(0, 4), shape=(0, 8), origin=(0, 3),
                  microns=(-1000000, 1000000), scale=(25, 200), aspect=(50, 200),
                  degrees=(45, 110), near=(10, 200), capacity=(0, MAPS), mode=(0, 2))
    check(p.keys() == ranges.keys() | {"cull", "position"}, "unknown spatial controls")
    for key, (lo, hi) in ranges.items():
        check(type(p[key]) is int and lo <= p[key] <= hi, "spatial plan "+key)
    check(type(p["cull"]) is bool and type(p["position"]) in (float, int)
          and -8 <= p["position"] <= 8, "spatial track")
    if p["recipe"] != 2:
        return 0., 1., 1., 90
    return (0., 1000., 100000., 1000000.)[p["origin"]], p["aspect"]/100, p["near"]/100, p["degrees"]


def lens(p, extent, result):
    eye, aspect, near, degrees = parameters(p)
    width, height = extent
    physical = f32(width/height)
    stretch = f32(physical/f32(aspect))
    angle = math.radians(degrees)
    y = 1 if degrees == 90 else 1/math.tan(angle/2)
    ideal = [y/aspect, 0, 0, 0, 0, y, 0, 0, 0, 0, 0, -1, 0, 0, near, 0]
    if result is None:
        return ideal, None
    expect(result["extent"], extent, "executed viewport")
    expect(result["lens"], bits(angle, near), "executed lens")
    expect(result["view"], bits(stretch, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0,
                                -eye*stretch, -eye, -eye, 1), "executed view")
    check("clip" in result, "evidence gap: missing executed clip matrix")
    raw = array(result["clip"], "missing encoded projection")
    check(len(raw) == 16, "encoded projection length")
    for value in raw:
        uint(value, "clip word")
    clip = floats(raw)
    # Validate the lens, allowing one rounding step for the runtime tangent.
    # Use the actual returned coefficients in every subsequent calculation.
    scale = f32(1/f32(math.tan(f32(angle)/2)))
    check(math.isfinite(clip[5]) and abs(raw[5]-bits(scale)[0]) <= int(degrees != 90),
          "projection FOV")
    xs = f32(clip[5]/physical)
    expected = floats(bits(xs*stretch, 0, 0, 0, 0, clip[5], 0, 0, 0, 0, 0, -1,
                           xs*f32(-eye*stretch), -eye*clip[5], near, eye))
    check(clip == expected, "worldToClip differs from executed lens")
    return ideal, clip


def relative(p, slot, on):
    # Row labels are mathematical, the wire matrix is column-major.
    x, y, z = 0., 0., -4.
    xx = yy = zz = 1.
    xy = yx = 0.
    if not on:
        z = 0.
    elif p["recipe"] == 0:
        u = p["position"]
        x, y, z = ((-u, 0., -4.), (u, 0., -4.), (0., -u, -4.),
                   (0., u, -4.), (0., 0., u-6))[p["plane"]]
    elif p["recipe"] == 1:
        x = p["position"]
        shape = p["shape"]
        if shape == 0:
            xx, yy, zz = 8., .2, .25
        elif shape == 1:
            z, zz = 0., 2.
        elif shape == 2:
            z = -.5
        elif shape == 3:
            y = -.75
        elif shape == 4:
            z = -1000000.
        elif shape == 5:
            xx, xy, yx, yy = .8, -.6, .6, .8
        elif shape == 6:
            xx, yy = 3., .25
        elif shape == 7:
            xx = -1.
        elif shape == 8:
            xy = 1.5
    elif p["recipe"] == 2:
        xx = yy = zz = p["scale"]/100
        tangent = 1 if p["degrees"] == 90 else math.tan(math.radians(p["degrees"])/2)
        x = xx + (4+zz)*(p["aspect"]/100)*tangent + p["microns"]/1e6
    elif slot:
        gap = p["microns"]/1e6
        x, y = (7+gap, -.75) if slot == 1 else (-6-gap, .75)
    return [xx, yx, 0., 0., xy, yy, 0., 0., 0., 0., zz, 0., x, y, z, 1.]


def inputs(row, previous, revision):
    info = row["frustum"]
    p = info["plan"]
    eye = parameters(p)[0]
    primary = int(p["recipe"] == 1 and p["shape"] == 3)
    enabled = [p["recipe"] == 3 or slot == primary for slot in range(3)]
    bindings = array(info["bindings"], "bindings")
    check(len(bindings) == 3, "missing spatial object")
    bodies, edits = [], []
    for i, (b, on) in enumerate(zip(bindings, enabled)):
        for field in ("box", "matrix", "relative"):
            check(field in b, f"evidence gap: object {i+1} lacks {field}")
        flat = i == 1
        low, high = ((-2, 0, -1), (1, 0, 1)) if flat else ((-1,)*3, (1,)*3)
        geometry = [int(flat), 1]
        expected = relative(p, i, on)
        actual = array(b["relative"], "relative matrix")
        check(len(actual) == 16 and all(type(x) is float and abs(x-y) <= 1e-12
              for x, y in zip(actual, expected)), f"object {i+1} relative transform")
        world = list(actual)
        if on:
            for axis in range(3):
                world[12+axis] += eye
        expect(b, dict(object=i+1, enabled=on, instance=[i, 1], geometry=geometry,
               box=[bits(*low), bits(*high)], relative=actual, matrix=bits(*world)),
               f"accepted object {i+1}")
        if previous is None:
            edits.append(["create", i+1, i, 1, on])
        else:
            if floats(b["matrix"]) != floats(previous[i]["matrix"]):
                edits.append(["move", i+1])
            if on != previous[i]["enabled"]:
                edits.append(["enable", i+1, on])
        if flat:
            sections = [(0, 1, [0, 1, 2], (-2, 0, 1)), (1, 1, [0, 2, 3], (-2, 0, 1))]
        else:
            vertices = positions(2)
            sections = [(2*j, 2, INDICES[6*j:6*j+3], floats(vertices[4*j])) for j in range(6)]
        bodies.append(dict(b, sections=sections))
    expect(row["edits"], edits, "scene changes")
    revision += len(edits)
    expect(row["revision"], revision, "scene revision")
    expect(row["draws"], sum(length for length, on in zip(LENGTHS, enabled) if on), "direct draws")
    source = bodies[primary]
    first, count, indices, vertex = source["sections"][0]
    check("proof" in info, "evidence gap: missing publication proof")
    expect(info["proof"], dict(sequence=row["sequence"], revision=revision,
           instance=[primary, 1], section=0, geometry=source["geometry"], default=[0, 1],
           material=[0, 1], override=None, map=sum(LENGTHS[:primary]), range=[first, count],
           indices=indices, vertex=bits(*vertex), matrix=source["matrix"],
           color=bits(.15, .75, .55, 1)), "publication proof")
    return bodies, enabled, revision


def analyze(row, bodies, enabled, result):
    p = row["frustum"]["plan"]
    n = row["sequence"]
    ideal, actual = lens(p, row["extent"], result)
    references, recipe = [], []
    for b in bodies:
        lo, hi = map(floats, b["box"])
        recipe.append(eight(lo, hi, b["relative"], ideal))
        if actual is not None:
            references.append(eight(lo, hi, floats(b["matrix"]), actual))
    report = dict(sequence=n, plan=p, enabled=enabled, ideal=recipe, encoded=references)
    if p["recipe"] == 2 and actual is not None:
        eye = parameters(p)[0]
        relative_x = bodies[0]["relative"][12]
        rounded_x = floats(bodies[0]["matrix"])[12]-eye
        report["translation"] = dict(eye=eye, intendedX=relative_x, encodedX=rounded_x,
                                     roundingMeters=rounded_x-relative_x)
    if result is None:
        return dict(report, unresolved="Work off")
    expect(result["publication"], [row["scene"], n, row["revision"], row["point"]], "producer")
    expect(result["mapCapacity"], MAPS, "map capacity")
    expect(result["capacity"], p["capacity"], "capacity")
    expect(result["culling"], p["cull"], "culling")
    expect(result["detailed"], p["mode"] == 2, "inspection")
    report.update(read_sections(result, bodies, LENGTHS, enabled, references, p["cull"],
                                p["capacity"], result["detailed"], n))
    return report


def verify_history(meta, records, close, text, objects):
    expect(meta["frustum"], dict(version=1, maps=MAPS), "spatial version")
    expect(meta["capacity"], 3, "capacity")
    check(uint(meta["run"], "run", 64) and type(meta["observe"]) is bool and
          meta["mode"] in ("live", "scheduled"), "spatial Run")
    expect(text.splitlines(), ["foundry-cpu-1 120 3 0 3 1 2",
           "1 1 0 configure cube 0 0 0.5 0.25 0 0 1 0 0 0 0 0 0 0", "1 2 0 burst 3"],
           "carrier history")
    check(not objects[0] and set(objects[1]) == {1, 2, 3} and all(
          f"object {i} key 0/1/{i-1} born 1 config 1 shape cube material 0 " in objects[1][i]
          for i in objects[1]), "carrier checkpoint")
    views, work = [], {}
    scene = previous = None
    revision = 3  # material, cube, asymmetric plane
    n = point = output = 0
    pending = False
    try:
        for r in records:
            if "sequence" in r:
                check(output == n and not pending, "missing output or Work")
                n += 1
                if not scene:
                    scene = uint(r["scene"], "scene", 64)
                    check(scene > 0, "null scene")
                for k, value in dict(sequence=n, scene=scene, tick=1, live=3, peak=3, pick=None).items():
                    expect(r[k], value, k)
                check(uint(r["point"], "producer", 64) > point and
                      len(array(r["extent"], "extent")) == 2 and
                      all(uint(v, "size") for v in r["extent"]), "publication")
                point = r["point"]
                if "counts" in r:
                    expect(r["counts"]["failed"], 0, "failed edit")
                info = r["frustum"]
                bodies, enabled, revision = inputs(r, previous, revision)
                previous = info["bindings"]
                pending = bool(meta["observe"] and info["plan"]["mode"])
                expect(r["workStatus"], int(pending), "Work admission")
                if not pending:
                    r["report"] = analyze(r, bodies, enabled, None)
                views.append(r)
            elif "output" in r:
                expect(r["output"], n, "output sequence")
                expect(r["producer"], point, "output producer")
                expect(r["present"], 0, "presentation")
                check(output+1 == n and uint(r["point"], "point", 64) > point
                      and uint(r["ui"], "UI"), "output")
                output, point = n, r["point"]
            else:
                check(pending and output == n and "work" in r, "unexpected delivery")
                expect(r["work"], n, "Work sequence")
                expect(r["after"], n, "delivery")
                check(type(r["closing"]) is bool and (not r["closing"] or n == close["sequence"]),
                      "closing")
                result = r["result"]
                expect(result["run"], meta["run"], "Work Run")
                check("failure" not in result, "Work failed")
                views[-1]["report"] = analyze(views[-1], bodies, enabled, result)
                work[n], pending = result, False
        check(n and output == n and not pending, "missing output or Work")
        expect(close["closed"], True, "close")
        expect(close["sequence"], n, "publications")
        expect(close["tick"], 1, "tick")
    except (ValueError, KeyError, TypeError, IndexError) as error:
        raise ValueError(f'Run {meta["run"]} scene {scene} sequence {n}: {error}') from error
    return views, work


def verify_schedule(meta, views, schedule):
    check("pressure" not in schedule, "mixed experiments")
    expect(schedule["frustum"], dict(version=1, frames=[v["frustum"]["plan"] for v in views]),
           "spatial schedule")


def compare_view(a, b, left, right, observe, at):
    for field in ("bindings", "proof"):
        expect(a["frustum"][field], b["frustum"][field], at+" "+field)
    if not observe:
        return "disabled"
    expect(a["workStatus"], b["workStatus"], at+" Work coverage")
    if not a["workStatus"]:
        return "off"
    n = a["sequence"]
    for field in ("view", "lens", "clip"):
        expect(left["work"][n][field], right["work"][n][field], at+" "+field)
    x, y = a["report"], b["report"]
    expect(x["fallbackCount"], y["fallbackCount"], at+" fallback count")
    if "unresolved" in x or "unresolved" in y:
        return "unresolved"
    if (x["fixed"], x["passed"], x["requested"]) != (y["fixed"], y["passed"], y["requested"]):
        return "different permitted boundary decisions"
    if x["prefix"] is None:
        return "statistics"
    if x["prefix"] == y["prefix"]:
        return "same prefix"
    if x["requested"] > x["effective"]:
        return "legal truncation"
    return "whole blocks reordered" if sorted(x["prefix"]) == sorted(y["prefix"]) else "permitted band change"


def summary(run):
    counts = Counter({"append fallbacks": 0, "unresolved": 0})
    for row in run["views"]:
        report = row["report"]
        if "unresolved" in report:
            counts[report["unresolved"]] += 1
            counts["unresolved"] += sum(report["enabled"])
            if "fallbackCount" not in report:
                continue
        counts["append fallbacks"] += report["fallbackCount"]
        if not report["plan"]["cull"]:
            counts["unculled"] += 1
            continue
        for i, on in enumerate(report["enabled"]):
            if on:
                decision = report["encoded"][i]["decision"]
                counts["enabled"] += 1
                counts[decision] += 1
                if report["prefix"] is None:
                    counts["statistics only"] += 1
                else:
                    counts["fixed samples"] += 1
                    if decision != "band":
                        paths = {"fixed": report["fixed"]}
                        if (report["requested"] == report["effective"] and
                                (decision == "retain" or not report["fallbackCount"])):
                            paths["full append"] = [entry[0] for entry in report["prefix"]]
                        for path, slots in paths.items():
                            counts[path+" clear"] += 1
                            counts[path+" false rejects"] += int(decision == "retain" and i not in slots)
                            counts[path+" false accepts"] += int(decision == "reject" and i in slots)
                    counts["full append" if report["requested"] == report["effective"] else
                           "truncated append"] += 1
    return dict(counts)


if __name__ == "__main__":
    from compare_storm import read
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("run", type=Path)
    parser.add_argument("--report", type=Path)
    args = parser.parse_args()
    try:
        data = read(args.run)
        check("frustum" in data, "expected Beyond the Frustum Run")
        counts = summary(data)
        print(data["run"], counts)
        if args.report:
            with args.report.open("x", encoding="utf-8") as output:
                json.dump(dict(run=data["run"], counts=counts,
                               samples=[row["report"] for row in data["views"]]), output, indent=2)
    except (KeyError, TypeError, ValueError, OSError, IndexError) as error:
        sys.exit(f"Cannot verify: {error}")
