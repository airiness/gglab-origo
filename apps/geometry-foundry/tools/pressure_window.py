"""Independent reader for the frozen Two Cubes window. Never infer a reservation past E."""

import hashlib
import math

from check_pressure import (CASES, GREEN, INDICES, RED, YAW, array, bits, check, expect, floats, positions, transform,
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


def execution(meta, row, n, *, output=False):
    # A journalled pressure operation allocates two graph/submission pairs from
    # one run-local ExecutionIds. Acquiring or retrying Present allocates none.
    operation = (n-1)*5 + 1
    graph = operation + (3 if output else 1)
    expect(row["execution"], [meta["run"], operation, graph, graph+1, row["point"]],
           "output execution" if output else "scene execution")


EYE = (.7, 1.5, 3.7)
DIRECT_CLEAR = (.006, .012, .024, 1)
MESH_CLEAR = (2/255, 3/255, 6/255, 1)
FOV = math.radians(47)


def camera():
    # Independent orthonormal basis for the fixed right-handed view.
    distance = math.sqrt(.7**2 + 1.24**2 + 3.7**2)
    horizontal = math.hypot(.7, 3.7)
    z = (.7/distance, 1.24/distance, 3.7/distance)
    x = (3.7/horizontal, 0, -.7/horizontal)
    y = (z[1]*x[2], z[2]*x[0]-z[0]*x[2], -z[1]*x[0])
    return x, y, z


def verify_camera(info, mesh):
    axes = camera()
    matrix = [v for column in zip(*axes) for v in (*column, 0)]
    matrix.extend(-sum(u*v for u, v in zip(axis, EYE)) for axis in axes)
    expect(info["clear"], bits(*(MESH_CLEAR if mesh else DIRECT_CLEAR)), "linear clear")
    for field, expected in (("camera", matrix+[1]), ("projection", [FOV, .1])):
        actual = [uint(i, field) for i in array(info[field], field)]
        check(len(actual) == len(expected) and all(
            abs(u-v) < 1e-6 for u, v in zip(floats(actual), expected)), "view "+field)


def verify_image(data, view, result):
    # Quantization happens twice: linear scene color, then the sRGB composite.
    def encode(value):
        v = round(255*value)/255
        return round(255*(1.055*v**(1/2.4)-.055 if v > .0031308 else 12.92*v))

    clear = bytes([*map(encode, MESH_CLEAR[:3]), 255])
    plan = view["pressure"]["plan"]
    w, h = view["extent"]
    if not plan["capacity"]:
        check(data == clear*(w*h), "zero-capacity clear")
        return
    case = CASES["uneven" if plan["uneven"] else "two-cubes"]
    blocks = [[(i, j) for j in range(length)] for i, length in enumerate(case.lengths)]
    # No Detailed result: require one *whole* legal prefix to explain the samples.
    candidates = [(blocks[i]+blocks[1-i])[:plan["capacity"]] for i in (0, 1)]
    if result and result["detailed"]:
        candidates = [[tuple(item[:2]) for item in result["list"] if item[2]]]
    right, up, back = camera()
    scale = math.tan(FOV/2)/h
    # Bound work even for large windows. Skip seams within 2 mm of any cube edge.
    step = max(1, max(w, h)//64)

    def centers(length):
        # A narrow axis may end before the first regular sample.
        return range(step//2, length, step) or (length//2,)

    sampled = 0
    for y in centers(h):
        for x in centers(w):
            dx, dy = (2*x+1-w)*scale, (h-2*y-1)*scale
            ray = tuple(dx*r + dy*u - b for r, u, b in zip(right, up, back))
            hits = []
            stable = True
            for slot, center in enumerate(case.origins):
                half = .1875 if case.mesh(slot) else .25
                c, s = math.cos(YAW[slot]), math.sin(YAW[slot])
                ox, oy, oz = EYE[0]-center, EYE[1]-.26, EYE[2]
                origin = (c*ox-s*oz, oy, s*ox+c*oz)
                direction = (c*ray[0]-s*ray[2], ray[1], s*ray[0]+c*ray[2])
                for face in range(6):
                    axis = face//2
                    if abs(direction[axis]) < 1e-10:
                        continue
                    plane = -half if face%2 else half
                    t = (plane-origin[axis])/direction[axis]
                    if t <= 0:
                        continue
                    edge = max(abs(origin[i]+t*direction[i]) for i in range(3) if i != axis)
                    if abs(edge-half) < .002:
                        stable = False
                    if edge < half:
                        hits.append((t, (slot, min(face, case.lengths[slot]-1))))
            if stable:
                offset = 4*(w*y+x)
                pixel = data[offset:offset+4]
                hits.sort()

                def matches(prefix):
                    for _, key in hits:
                        if key in prefix:
                            return pixel == (GREEN if key == (1, 1) else RED)
                    return pixel == clear

                candidates = [prefix for prefix in candidates if matches(prefix)]
                check(candidates, f"Mesh pixel {x},{y} sequence {view['sequence']}")
                sampled += 1
    check(sampled > 0, f"no stable Mesh samples for sequence {view['sequence']}")


def verify_render(meta, row, case, plan, n):
    columns = {"color", "draws", "editUs", "edits", "execution", "extent", "lit", "live", "peak",
               "pick", "point", "prepareUs", "pressure", "revision", "scene", "sequence", "tables",
               "tick", "triangles", "upload", "workStatus"}
    check(row.keys() <= columns | {"counts", "mesh", "terminalPanel", "lastEmission", "drained",
                                    "recovery", "bookmark"}, "unexpected pressure fields")
    check(row["pressure"].keys() == {"plan", "bindings", "camera", "clear", "projection", "proof",
                                     "required", "outstanding"}, "pressure inputs")
    execution(meta, row, n)
    check(uint(row["color"], "scene color", 64), "empty color revision")
    mesh = meta["pressure"]["path"] == "mesh"
    verify_camera(row["pressure"], mesh)
    expect(row["lit"], not mesh, "light selection")
    expect(row["triangles"], 0 if mesh else 24, "direct triangles")
    expect(row["draws"], 0 if mesh else case.demand, "direct draws")
    if mesh:
        capacity = plan["capacity"]
        expect(row["mesh"], dict(capacity=capacity, cull=False, experimental=capacity < case.maps,
                                  mayTruncate=capacity < case.demand, indirectDraws=int(capacity > 0)),
               "Mesh receipt")
    else:
        check("mesh" not in row, "unexpected Mesh receipt")


def verify_output(meta, row, view, generation):
    execution(meta, row, view["sequence"], output=True)
    expect(row["source"], [view[k] for k in ("scene", "sequence", "revision", "point", "color")],
           "composite source")
    common = {"execution", "source", "ui", "output", "point", "producer", "present"}
    check(bool(uint(row["ui"], "UI")) != meta.get("hideControls", False), "control overlay")
    if meta["pressure"]["target"] == "window":
        check(row.keys() == common | {"generation", "retries"}, "window output fields")
        uint(row["retries"], "Present retries")
        expect(row["present"], 0, "presentation")
        current = uint(row["generation"], "generation", 64)
        check(current >= generation, "stale swapchain")
        return current
    check(row.keys() == common | {"file", "sha256"}, "offscreen output fields")
    expect(row["present"], None, "offscreen presentation")
    name = f'color-{view["sequence"]}.rgba'
    expect(row["file"], name, "image origin")
    return generation


def read_image(directory, row, view):
    path = directory / row["file"]
    check(path.is_file() and not path.is_symlink(), "missing replay image")
    data = path.read_bytes()
    w, h = view["extent"]
    check(len(data) == 4*w*h, "incomplete replay image")
    expect(row["sha256"], hashlib.sha256(data).hexdigest(), "replay bytes")
    return data


def verify_history(meta, records, close, text, objects, directory=None):
    header = meta["pressure"]
    budget = uint(header["budget"], "budget")
    traced = header["version"] == 2
    generation = 1
    files = []
    if traced:
        path, target = header["path"], header["target"]
        expect(header, dict(version=2, maps=12, budget=budget, path=path, target=target),
               "pressure header")
        check(meta.keys() <= {"run", "capacity", "observe", "mode", "pressure", "hideControls",
                              "planned", "scheduleSha256"}, "unexpected pressure metadata")
        check(path in ("direct", "mesh") and target in ("window", "offscreen"), "unknown render path")
        check(target == "window" or directory is not None and meta["mode"] == "scheduled"
              and meta.get("hideControls") is True,
              "offscreen replay contract")
    else:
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
            check(len({"sequence", "output", "work", "reclaimed", "acquire"}.intersection(row)) == 1,
                  "ambiguous journal row")
            if not traced:
                check(not {"execution", "source", "mesh", "acquire", "file"}.intersection(row),
                      "unexpected legacy evidence")
            if "acquire" in row:
                check(traced and target == "window" and row.keys() == {"acquire", "after", "generation"}
                      and n == output and uint(row["acquire"], "acquire") <= 2, "invalid acquire retry")
                expect(row["after"], n, "acquire advanced scene")
                if meta["mode"] == "scheduled":
                    check(n < uint(meta["planned"], "planned", 64), "acquire after scheduled end")
                check(uint(row["generation"], "generation", 64) >= generation, "stale acquisition")
                generation = row["generation"]
            elif "sequence" in row:
                n += 1
                at = f"sequence {n}"
                check(output == n-1, "missing output")
                info = row["pressure"]
                plan = info["plan"]
                if "terminalPanel" in row:
                    check(not meta.get("hideControls"), "terminal panel without UI")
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
                if traced:
                    verify_render(meta, row, case, plan, n)
                    # This host waits for the previous composite before acquiring the
                    # single reusable lease. Resizing replaces the underlying texture.
                    same_extent = views and views[-1]["extent"] == row["extent"]
                    expect(row["color"], views[-1]["color"]+2 if same_extent else 1, "leased color")
                else:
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
                check(n == output+1, "output coverage")
                expect(row["output"], n, "output sequence")
                expect(row["producer"], point, "output producer")
                check(uint(row["point"], "output point", 64) > point, "output coverage")
                if traced:
                    generation = verify_output(meta, row, views[-1], generation)
                    if target == "offscreen":
                        files.append(row)
                else:
                    expect(row["present"], 0, "presentation")
                    check(uint(row["ui"], "UI") > 0, "missing UI")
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
                if traced:
                    check(row.keys() == {"work", "after", "selected", "closing", "result"}, "Work fields")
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
        if traced and directory is not None:
            for image, view in zip(files, views):
                at = f"image {view['sequence']}"
                pixels = read_image(directory, image, view)
                if path == "mesh":
                    verify_image(pixels, view, work.get(view["sequence"]))
            files = {f"color-{i+1}.rgba" for i in range(n)} if target == "offscreen" else set()
            check({p.name for p in directory.glob("color-*.rgba")} == files, "replay file inventory")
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
