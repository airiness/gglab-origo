"""Read a relocated Foundry run using a separately supplied trusted Capture reader."""

import argparse
import json
import math
from pathlib import Path
import struct
import subprocess
import sys


BURST = 1024
FACES = 6
SLICE = 1024
SLOTS = {"slot", "mapping", "expanded"}
RED, GREEN, BLUE = (bytes.fromhex(s) for s in ("ff0000ff", "00ff00ff", "0000ffff"))


def check(condition, field):
    if not condition:
        raise ValueError(field)


def bits(*values):
    return list(struct.unpack(f"<{len(values)}I", struct.pack(f"<{len(values)}f", *values)))


def read(reader, *args):
    result = subprocess.run([sys.executable, "-I", "-B", "-S", reader, *args],
                            stdout=subprocess.PIPE, stderr=subprocess.PIPE)
    if result.returncode:
        raise ValueError(f"{args[0]}: {result.stderr.decode(errors='replace')}")
    return json.loads(result.stdout)


def expected(plan, data):
    """Hand schedules. Entries are tick, purpose, live count, edit prefix and table rows."""
    warm = (0, "warm", 0, 0, [0, 2, 2, 0])
    clean = [0] * 4
    create = [1, 0, 0, FACES]
    births = [[121, 1, 0, 1, 0]]
    contact = [[122, 1, "contact", 0.247159375]]
    capacity = [1, FACES]
    rejected = []
    if plan == "bindings":
        contact = []
        end = [121, 1, 0, 0, 1]
        schedule = [(121, "view", 1, i, rows) for i, rows in
                    [(1, [1, 2, 2, 6]), (2, [1, 0, 0, 1]), (2, clean),
                     (3, clean), (4, clean), (5, [0, 0, 0, 1])]]
        source = 6
    elif plan in ("even", "odd"):
        end = [124, 1, 1, 0, 0]
        schedule = [(0, "warm", 1, 1, [1, 2, 2, FACES]), (0, "retire", 0, 2, [1, 0, 0, 0])]
        if plan == "odd":
            schedule += [(119, "view", 0, 2, clean), (121, "view", 1, 3, create),
                         (123, "view", 0, 4, [1, 0, 0, 0])]
        else:
            schedule += [(n, "view", 0, 2, clean) for n in (120, 122, 124)]
        source = 4
    else:
        births += [[122, i + 2, 0, 2, i] for i in range(BURST)]
        end = [122, BURST + 1, 1, 0, BURST]
        capacity = [BURST + (plan != "slot"), FACES * (BURST + (plan == "expanded"))]
        schedule = [warm, (121, "view", 1, 1, create)]
        final = [BURST + 1, 0, 0, FACES * BURST]
        if plan != "expanded":
            rejection = dict(object=BURST + 1, revision=BURST + 5, accepted=BURST - 1,
                             after=2, field="instanceCapacity")
            if plan == "mapping":
                rejection.update(field="materialMapCapacity", map=[FACES, BURST * FACES, 0])
            rejected.append(rejection)
            schedule.append((122, "intermediate", BURST - 1, BURST + 1,
                             [BURST, 0, 0, FACES * (BURST - 1)]))
            final = create
        schedule.append((122, "view", BURST, BURST + 2, final))
        source = 2 if plan == "slot" else len(schedule)
    check(data["capacity"] == capacity, "capacity")
    check(data["births"] == births, "births")
    check(data.get("deaths", []) == contact and data["end"] == end, "lifetime")
    check(data.get("rejections", []) == rejected, "partial rejection")
    return schedule, source


def edits(plan, data, gaps):
    scene = data["scene"]
    rows = data["edits"]
    actions = [("create", 0), ("remove", 0)] if plan in ("even", "odd") else []
    if plan != "even":
        actions.append(("create", 1))
    if plan in SLOTS or plan == "odd":
        actions.append(("remove", 1))
    if plan in SLOTS:
        actions.extend(("create", i + 2) for i in range(BURST))
    if plan == "bindings":
        actions += [("rebind", 1)] + [("override", 1)] * 3
    revisions = list(range(5, 5 + len(actions)))
    if plan == "bindings" and len(rows) < len(actions):
        missing = sorted(set(revisions) - {e["revision"] for e in rows})
        check(missing and min(missing) >= 7, "missing binding")
        gaps.append(f"accepted edit revisions {missing}, history incomplete")
        revisions = [i for i in revisions if i not in missing]
    check([(e["revision"], e["action"], e["object"]) for e in rows] ==
          [(i, *actions[i-5]) for i in revisions], "edit order")
    for e in rows:
        n = e["object"]
        recycled = n == BURST + 1 and plan != "expanded"
        instance = [scene, 0, 2] if recycled else [scene, n - 1, 1]
        if plan in ("even", "odd"):
            instance = [scene, 0, n + 1]
        check(e["id"] == instance, f"instance of object {n}")
        mesh = int(plan == "bindings" and e["revision"] >= 6)
        check(e["geometry"] == [scene, mesh, 1], f"geometry of object {n}")
        material = None
        if plan == "bindings":
            a, b = [scene, 0, 1], [scene, 1, 1]
            material = {5: b, 7: a, 9: b}.get(e["revision"])
            if e["action"] == "override":
                check(e["previous"] == (a if e["revision"] == 8 else None)
                      and e["section"] == 1 and e["effective"] == (material or a), "override edit")
        check(e["override"] == material, "override material")


def burst_pixels(raw, data, width):
    # Sample rays across the viewport. Bracket each box by shrinking and growing
    # it 2 mm to skip raster edge ties. Any intersection is red in this plan.
    boxes = []
    for e in data["edits"]:
        if e["action"] != "create" or e["object"] == 1:
            continue
        m = struct.unpack("<16f", struct.pack("<16I", *e["transform"]))
        c, s = m[0]*2, m[8]*2
        check(m[5] == .5 and m[2] == -m[8] and m[10] == m[0] and
              math.isclose(c*c+s*s, 1, abs_tol=1e-6), "burst orientation")
        x, y, z = -m[12], .26-m[13], 2-m[14]
        boxes.append((x*c-z*s, y, x*s+z*c, c, s))

    def hit(dx, dy, half):
        for x, y, z, c, s in boxes:
            near, far = .1, math.inf
            for origin, direction in ((x, dx*c+s), (y, dy), (z, dx*s-c)):
                if direction == 0:
                    if abs(origin) > half:
                        break
                    continue
                a, b = (-half-origin)/direction, (half-origin)/direction
                near, far = max(near, min(a, b)), min(far, max(a, b))
                if near > far:
                    break
            else:
                return True
        return False

    colors = set()
    step = width // 8
    for y in range(step//2, width, step):
        for x in range(step//2, width, step):
            dx, dy = (2*x+1)/width-1, 1-(2*y+1)/width
            inside = hit(dx, dy, .25-.002)
            if not inside and hit(dx, dy, .25+.002):
                continue
            color = RED if inside else BLUE
            colors.add(color)
            offset = (y*width+x)*4
            check(raw[offset:offset+4] == color, f"burst pixel {x},{y}")
    check(colors == {RED, BLUE}, "burst sample coverage")


def pixels(root, plan, data):
    raw = (root / "color.rgba").read_bytes()
    width = 64
    check(len(raw) == width * width * 4, "image length")
    if plan in ("mapping", "expanded"):
        check({raw[i:i+4] for i in range(0, len(raw), 4)} == {RED, BLUE}, "burst palette")
        burst_pixels(raw, data, width)
        return
    if plan == "even":
        check(raw == BLUE * width**2, "empty frame")
        return
    # Transform each camera ray into Q's yawed local axes. The centre is on the
    # optical axis at depth 2 m. The nearest entering slab identifies the face.
    matrix = next(e["transform"] for e in data["edits"] if e["object"] == 1)
    m = struct.unpack("<16f", struct.pack("<16I", *matrix))
    check(matrix[12:] == bits(0, .26, 0, 1), "Q translation")
    cosine, sine = m[0] * 2, m[8] * 2
    check(math.isclose(cosine**2 + sine**2, 1, abs_tol=1e-6) and m[5] == .5 and
          m[2] == -m[8] and m[10] == m[0], "Q orientation")
    half = .1875 if plan == "bindings" else .25
    for y in range(width):
        for x in range(width):
            dx, dy = (2*x+1)/width-1, 1-(2*y+1)/width
            near, far, face = 0, math.inf, None
            for axis, (origin, direction) in enumerate((
                    (-2*sine, dx*cosine+sine), (0, dy), (2*cosine, dx*sine-cosine))):
                left, right = sorted(((-half-origin)/direction, (half-origin)/direction))
                if left > near:
                    near, face = left, (axis, direction > 0)
                far = min(far, right)
            color = GREEN if plan == "bindings" and face == (0, True) else RED
            offset = (y*width+x)*4
            check(raw[offset:offset+4] == (color if near <= far else BLUE), f"pixel {x},{y}")


def key(slot, generation=1):
    return {"slot": slot, "generation": generation}


def section(data, pub, evidence, selected, gaps):
    n = pub["sequence"]
    sample = evidence["section"]
    if not sample:
        gaps.append(f"view {n} section")
        return
    binding = sample["binding"]
    geometry = selected["geometry"][1]
    mesh = data["meshes"][geometry]
    check(mesh["id"] == selected["geometry"] and binding["geometry"] == key(geometry),
          f"view {n} geometry")
    check(binding["instance"] == key(*selected["id"][1:]) and binding["section"] == 1,
          f"view {n} instance")
    extent = .375 if geometry else .5
    if "box" not in mesh:
        gaps.append(f"view {n} box")
    else:
        check(mesh["box"] == [bits(*([v]*3)) for v in (-extent, extent)], f"view {n} box")
    check(sample["objectToWorld"] == selected["transform"] and sample["rasterEnabled"],
          f"view {n} transform")
    check(mesh["sections"][1] == [2, 2, [data["scene"], 0, 1]] and
          sample["firstTriangle"] == sample["triangleCount"] == 2, f"view {n} range")
    check(sample["indices"] == mesh["indices"][6:9] == [4, 5, 6], f"view {n} first index")
    check(sample["position"] == mesh["positions"][4] == bits(-extent, -extent, -extent),
          f"view {n} position")
    override = {1: 1, 4: 0, 6: 1}.get(n) if data["plan"] == "bindings" else None
    effective = override or 0
    check(binding["defaultMaterial"] == key(0) and
          binding["overrideMaterial"] == (key(override) if override is not None else None) and
          binding["effectiveMaterial"] == key(effective) and
          data["materials"][effective]["id"] == [data["scene"], effective, 1] and
          sample["linearRgba"] == data["materials"][effective]["rgba"] ==
          bits(1-effective, effective, 0, 1), f"view {n} material")
    check(bool(sample["upload"]) == bool(pub["counts"][3]), f"view {n} mapping upload")
    if pub["work"] == "available":
        check(evidence["results"]["check"] is not None, f"view {n} consumer")


def snapshots(root, reader, data, pub, attempt, live, gaps):
    n = pub["sequence"]
    count = pub["draws"] if pub["work"] == "available" else 0
    items = []
    first_view = None
    for start in range(0, max(count, 1), SLICE):
        path = root / (f"view-{n}" + (f"-{start}" if start else ""))
        view = read(reader, path)["execution"]
        work = view["work"]
        if first_view is None:
            first_view = view
        check(all(view[k] == first_view[k] for k in view if k != "work") and
              work["first"] == start and work["limit"] == min(SLICE, count-start) and
              work["counts"] == first_view["work"]["counts"] and
              work["state"] == pub["work"], f"view {n} slice {start}")
        items.extend(work["items"] or [])
    primary = view["primary"]["id"]
    check([int(primary[k]) for k in ("graph", "submission")] == pub["graph"], f"view {n} graph")
    check([int(primary[k]) for k in ("run", "operation", "point")] ==
          [data["run"], attempt["operation"], pub["point"]] and
          view["publication"] == dict(scene=str(data["scene"]), revision=str(pub["revision"]),
                                      sequence=str(n)), f"view {n} submission")
    scene = view["scene"]
    check(int(view["color"]) == pub["color"] and int(scene["uploadBytes"]) == pub["bytes"] and
          list(map(int, scene["uploadCounts"])) == pub["counts"], f"view {n} receipt")
    output = data["output"]
    if output and n == output["source"]:
        check(view["output"]["producer"] == primary and
              int(view["output"]["id"]["point"]) == output["point"] and
              view["presentation"] == "offscreen", "output graph")
    else:
        check(view["output"] is None, f"view {n} unexpected output")
    if live:
        section(data, pub, scene, live[max(live)], gaps)
    if count:
        check(work["counts"]["requested"] == work["counts"]["effective"] == len(items) == count,
              f"view {n} counts")
        remaining = {tuple(e["id"][1:]) for e in live.values()}
        for offset in range(0, count, FACES):
            slot, _, generation, _ = items[offset]
            check((slot, generation) in remaining and items[offset:offset+FACES] ==
                  [[slot, i, generation, 1] for i in range(FACES)], f"view {n} Work[{offset}]")
            remaining.remove((slot, generation))
        check(not remaining, f"view {n} incomplete Work")
        check(pub["worldToClip"] == bits(1,0,0,0, 0,1,0,0, 0,0,0,-1, 0,-.26,.1,2) and
              pub["worldToView"] == bits(1,0,0,0, 0,1,0,0, 0,0,1,0, 0,-.26,-2,1),
              f"view {n} matrix")
    else:
        check(work["counts"] is None and work["items"] is None, "unavailable Work")
    return view


def drain_record(reason, sequence, point, prefix, count, cancelled=False):
    return dict(reason=reason, sequence=sequence, point=point, throughEdit=prefix,
                afterAttempt=count, cancelled=cancelled)


def check_recovery(attempt, drain, observed, previous_point, prefix, count, number):
    result = attempt["result"]
    check(number < 4 and result in ("retry", "cancellation-pending") and
          "sequence" not in attempt, "invalid retry")
    pending = result == "cancellation-pending"
    check(drain == drain_record("recovery", attempt["after"], previous_point, prefix, count, pending),
          "unsettled retry")
    operation = attempt["operation"]
    if not observed:
        check("execution" not in attempt, "unobserved execution")
        return operation
    execution = attempt["execution"]
    graph, submission = execution["graph"], execution["submission"]
    status = execution["status"]
    check(execution["point"] == 0, "rejected submission has a point")
    if status == "none":
        check(graph == submission == 0 and not pending, "pre-record refusal")
    else:
        check(graph > operation and (not submission or submission > graph), "attempt identity")
        if status == "not-enqueued":
            check(submission > 0, "missing queue attempt")
        else:
            check(status in ("recorded", "failed", "cancelled") and
                  (not submission or status == "failed"), "invalid rejected execution")
    if attempt.get("reason") in ("colorSlots", "frameSlots"):
        check(status == "none", "slot refusal after recording")
    return submission or graph or operation


def verify(root, plan, mode, reader, no_output=False):
    data = json.loads((root / "replay.json").read_bytes())
    capture = mode != "plain"
    check(data["plan"] == plan and data["capture"] == capture and
          data["groups"] == (1 if mode == "limited" else 8), "plan")
    recipe = "last-slot.txt" if plan in SLOTS else "one-tick-lifetime.txt"
    reference = Path(__file__).resolve().parents[1] / "recipes" / recipe
    check((root / "recipe.txt").read_text() == reference.read_text(), "recording")
    schedule, source = expected(plan, data)
    gaps = []
    edits(plan, data, gaps)
    pubs = data["publications"]
    check(len(pubs) == len(schedule), "publication count")
    points = [p["point"] for p in pubs]
    check(data["completed"] == points == sorted(set(points)) and points[0] > 0, "completion")
    if capture:
        graphs = [i for p in pubs for i in p["graph"]]
        check(len(set(graphs)) == 2 * len(pubs) and min(graphs) > 0, "graph reuse")
    check(all(0 <= e["after"] < len(pubs) for e in data["edits"]), "unpublished edit")
    check(data["closed"], "session close")
    drains = iter(data["drained"])
    attempt_count = 0
    live, views = {}, {}
    attempts = iter(data["attempts"])
    operation = 0
    for n, (tick, purpose, size, prefix, rows) in enumerate(schedule, 1):
        pub = pubs[n-1]
        revision = 4 + prefix  # Two immutable materials and two geometries.
        for edit in data["edits"]:
            if edit["after"] != n-1:
                continue
            check((pubs[n-2]["revision"] if n > 1 else 4) < edit["revision"] <= revision,
                  f"view {n} edit interval")
            if edit["action"] == "remove":
                del live[edit["object"]]
            else:
                live[edit["object"]] = edit
        expected_ids = set(range(2, size+2)) if size > 1 else set(range(1, size+1))
        if purpose == "warm" and size:
            expected_ids = {0}
        check(set(live) == expected_ids and pub["size"] == size, f"view {n} live set")
        check((pub["sequence"], pub["throughEdit"], pub["revision"]) == (n, prefix, revision),
              f"view {n} publication")
        check(pub["counts"] == rows and pub["bytes"] == sum(a*b for a,b in zip(rows, (112,64,48,32))),
              f"view {n} table upload")
        released = False
        number = 0
        while True:
            a = next(attempts, None)
            number += 1
            attempt_count += 1
            check(a and a["operation"] > operation and
                  (a["after"], a["tick"], a["purpose"], a["desired"], a["accepted"], a["revision"]) ==
                  (n-1, tick, purpose, BURST if purpose == "intermediate" else size, size, revision),
                  f"view {n} attempt")
            operation = a["operation"]
            if a["result"] == "submitted":
                check(a["sequence"] == n and "released" not in a and "execution" not in a,
                      f"view {n} submission")
                if capture:
                    graph, submission = pub["graph"]
                    check(operation < graph < submission, f"view {n} graph order")
                    operation = submission
                break
            operation = check_recovery(a, next(drains, None), capture, points[n-2] if n > 1 else 0,
                                       prefix, attempt_count, number)
            if a.get("reason") == "colorSlots" and plan == "slot" and n == 4:
                check(not released and a.get("released") == dict(source=1, producer=points[0],
                      color=pubs[0]["color"]), "wrong color lease")
                released = True
            else:
                check("released" not in a, "unexpected release")
        if plan == "slot" and n == 4:
            check(released, "lease retry")
        if n == 2 and plan in SLOTS:
            check(next(drains, None) == drain_record("source", n, points[n-1], prefix, attempt_count),
                  "A completion")
        if purpose in ("intermediate", "retire"):
            reason = "warm" if purpose == "retire" else purpose
            check("draws" not in pub and "color" not in pub and
                  next(drains, None) == drain_record(reason, n, points[n-1], prefix, attempt_count),
                  "intermediate")
            continue
        check(pub["draws"] == FACES*size and pub["triangles"] == 12*size, f"view {n} draws")
        upload = (plan == "bindings" and n <= 2) or (plan in SLOTS and n == 2) or (purpose == "warm" and size)
        stream_bytes = 24 * 3 * 4 + 12 * 3 * 4  # FP32 positions and uint32 indices.
        check(pub["geometryUploads"] == int(upload) and pub["streamBytes"] == (stream_bytes if upload else 0),
              f"view {n} cube streams")
        if capture and size:
            check(pub["work"] == "available" or (mode == "limited" and pub["work"] == "budget-full"),
                  f"view {n} missing Work")
            if pub["work"] == "available":
                check(n <= pub["deliveredAfter"] <= len(pubs), f"view {n} delivery order")
            else:
                check("deliveredAfter" not in pub and "worldToClip" not in pub, "spurious delivery")
        else:
            check(pub["work"] == "not-selected", f"view {n} unexpected Work")
        if capture:
            views[n] = snapshots(root, reader, data, pub, a, live, gaps)
    check(next(attempts, None) is None, "extra attempt")
    check(next(drains, None) == drain_record("finish", len(pubs), points[-1], schedule[-1][3],
                                            attempt_count) and next(drains, None) is None,
          "final settlement")
    out = data["output"]
    if no_output:
        check(out is None and not (root / "color.rgba").exists(), "unexpected output")
    else:
        check(out["status"] == "complete" and out["file"] == "written" and out["point"] > points[-1] and
              (out["source"], out["producer"], out["color"]) ==
              (source, points[source-1], pubs[source-1]["color"]), "output origin")
        pixels(root, plan, data)
    if capture:
        early = read(reader, root / "early")["execution"]
        original = next(v for v in views.values() if v["work"]["state"] == "available")
        check(early["primary"] == original["primary"] and early["work"]["state"] == "pending" and
              original["work"]["state"] == "available" and int(early["cutoff"]) < int(original["cutoff"]),
              "early cutoff")
        # Work results and a later output may arrive after the first freeze.
        check(all(early[k] == original[k] for k in ("publication", "color", "dictionary")) and
              all(early["scene"][k] == original["scene"][k] for k in original["scene"]
                  if k != "results") and early["output"] is None, "early inputs")
    if capture and plan == "bindings":
        check(pubs[0]["deliveredAfter"] >= 2, "missing delayed result")
        if mode == "limited":
            check(any(p["work"] == "budget-full" for p in pubs), "missing budget rejection")
        else:
            review = read(reader, root/"view-3", "--override-history",
                          *(root/f"view-{i}" for i in range(4, 7)))["overrideHistory"]
            if review["gap"]:
                gaps.append(f"override gap {review['gap']}, verified consumption {review['verifiedConsumption']}")
            else:
                check(review["through"] == "6", "incomplete overrides")
    return dict(plan=plan, run=str(data["run"]), views=list(views), gaps=gaps)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("root", type=Path)
    parser.add_argument("plan", choices=sorted(SLOTS | {"even", "odd", "bindings"}))
    parser.add_argument("mode", choices=["plain", "capture", "limited"])
    parser.add_argument("reader", type=Path, nargs="?")
    parser.add_argument("--no-output", action="store_true")
    args = parser.parse_args()
    if args.mode != "plain" and not args.reader:
        parser.error("Supply a trusted capture-reader.pyz")
    try:
        report = verify(args.root, args.plan, args.mode, args.reader, args.no_output)
    except (KeyError, ValueError, OSError, TypeError, IndexError) as error:
        sys.exit(f"Verification failed: {error}")
    print(json.dumps(report))
    sys.exit(3 if report["gaps"] else 0)
