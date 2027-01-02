"""Verify a relocated capacity sweep run against an independently specified plan."""

import argparse
from dataclasses import dataclass
import hashlib
import json
import math
from pathlib import Path
import struct
import sys

sys.path.insert(0, str(Path(__file__).resolve().parent))
from check_offscreen import BLUE, GREEN, RED, bits, check, drain_record, key, read


# Rotation channel 5, sample 0, seed/emitter/ordinal zero. Each cube is a
# separate T1 burst. Freeze the independent 53-bit numerators in emission order.
YAW = [math.tau * n / 2**53 for n in (
    2688133479351102, 3435967894806604, 5036059293584049, 8813557551794536,
    5343006923248076, 1515708413564076, 8270378478309702, 3762310046662922,
    5437082675261336, 6687074295818493)]
ORIGIN = (-.625, .625)
FACES = 6
ARGUMENT_BYTES = 3 * 4  # uint32 dispatch dimensions
DRAW_HEADER_BYTES = 4 * 4  # count, flags and two serial words
INDIRECT_ACCESS = 2  # color and depth attachments come first
WORLD_ATOL = 1e-5  # metres, including FP32 multiply-add contraction
# Unit cube, four signed corners per face, +X, -X, +Y, -Y, +Z, -Z.
CORNERS = ("+-+ +-- ++- +++", "--- --+ -++ -+-", "-++ +++ ++- -+-",
           "--- +-- +-+ --+", "--+ +-+ +++ -++", "+-- --- -+- ++-")


def positions(side):
    return [bits(*(side/2 if sign == "+" else -side/2 for sign in corner))
            for face in CORNERS for corner in face.split()]


INDICES = [4 * i + j for i in range(FACES) for j in (0, 1, 2, 0, 2, 3)]
EMPTY_ITEM = [0]*4
EMPTY_CHECK = dict(status=0, instance=[0, 0], geometry=[0, 0], section=0, map=0,
                   material=[0, 0], range=[0, 0], indices=[0]*3, local=[0]*4, world=[0]*4)


@dataclass(frozen=True)
class Workload:
    name: str
    origins: tuple = ORIGIN
    slots: int = 2
    maps: int = 12
    enabled: bool = True
    outside: bool = False
    uneven: bool = False
    # The outside plan enables frustum culling. Its stock recipe rejects both cubes.
    in_frustum: tuple = ()

    def mesh(self, slot):
        return int(self.uneven and slot == 1)

    @property
    def lengths(self):
        return tuple(FACES-self.mesh(slot) for slot in range(len(self.origins)))

    @property
    def tested(self):
        return len(self.origins) if self.enabled else 0

    @property
    def passing_slots(self):
        return self.in_frustum if self.outside else tuple(range(self.tested))

    @property
    def passed(self):
        return tuple(self.lengths[i] for i in self.passing_slots)

    @property
    def demand(self):
        return sum(self.passed)


TWO = Workload("two-cubes")
CASES = {case.name: case for case in (
    TWO, Workload("uneven", uneven=True), Workload("empty", ()),
    Workload("disabled", enabled=False), Workload("outside", (7, 8), outside=True),
    Workload("ten-cubes", ORIGIN + tuple(range(4, 12)), slots=10, maps=66))}


def floats(words):
    return struct.unpack(f"<{len(words)}f", struct.pack(f"<{len(words)}I", *words))


def transform(slot, case):
    c, s = .5 * math.cos(YAW[slot]), .5 * math.sin(YAW[slot])
    return bits(c, 0, -s, 0, 0, .5, 0, 0, s, 0, c, 0, case.origins[slot], .26, 0, 1)


def version(mesh):
    # A logical content version, scoped by the separate scene binding. Exclude
    # scene IDs so the immutable source can be compared across fresh Runs.
    layout = [[start, count, material[1:]] for start, count, material in mesh["sections"]]
    source = [mesh["positions"], mesh["indices"], mesh["box"], layout]
    return hashlib.sha256(json.dumps(source, separators=(",", ":")).encode()).hexdigest()


def expect(value, expected, at):
    # JSON booleans and floats can compare equal to Python integers. Compare
    # typed leaves, including inside lists and count/identity dictionaries.
    check(type(value) is type(expected), f"{at} expected {type(expected).__name__}")
    if isinstance(expected, dict):
        check(value.keys() == expected.keys(), at+" fields")
        for k, v in expected.items():
            expect(value[k], v, f"{at}.{k}")
    elif isinstance(expected, list):
        check(len(value) == len(expected), at+" length")
        for i, v in enumerate(expected):
            expect(value[i], v, f"{at}[{i}]")
    else:
        check(value == expected, at)


def array(value, at):
    check(type(value) is list, at+" expected list")
    return value


def uint(value, at, width=32):
    check(type(value) is int and 0 <= value < 2**width, at+" expected unsigned integer")
    return value


def decimal(value, at):
    # Snapshot identifiers use canonical decimal strings, unlike replay.json.
    check(type(value) is str and value.isascii() and value.isdecimal() and
          len(value) <= 20 and 0 < int(value) < 2**64 and str(int(value)) == value, at)
    return int(value)


def frozen(data, case):
    scene = uint(data["scene"], "scene", 64)
    check(uint(data["run"], "run", 64) > 0 and scene > 0 and data["plan"] == case.name,
          "run or scene")
    expect(data["capacity"], [case.slots, case.maps], "capacity")
    expect(data["groups"], 2, "groups")
    size = len(case.origins)
    expect(data.get("births", []), [[1, i, 0, i, 0] for i in range(1, size+1)], "births")
    expect(data["end"], [1, size, 0, 0, size], "frozen world")
    for k in ("deaths", "rejections"):
        expect(data.get(k, []), [], k)
    red, green = [scene, 0, 1], [scene, 1, 1]
    expect(data["materials"], [dict(id=red, rgba=bits(1, 0, 0, 1)),
                               dict(id=green, rgba=bits(0, 1, 0, 1))], "palette")
    meshes = array(data["meshes"], "meshes")
    check(len(meshes) == 2, "geometry pool")
    for slot, mesh in enumerate(meshes):
        expect(mesh["id"], [scene, slot, 1], "geometry identity")
        side = (1, .75)[slot]
        expect(mesh["positions"], positions(side), "positions")
        expect(mesh["indices"], INDICES, "indices")
        expect(mesh["box"], [bits(*([v]*3)) for v in (-side/2, side/2)], "bounds")
        sections = [[2*i, 2, red] for i in range(FACES)]
        if slot == 1 and case.uneven:
            sections[-2:] = [[8, 4, red]]
        expect(mesh["sections"], sections, "sections")
    check(len(array(data["edits"], "edits")) == size, "edit history")
    for slot, edit in enumerate(data["edits"]):
        expected = dict(action="create", after=0, revision=5+slot, object=1+slot,
                        id=[scene, slot, 1], geometry=meshes[case.mesh(slot)]["id"],
                        transform=transform(slot, case), override=green if slot == 1 else None)
        if not case.enabled:
            expected["rasterEnabled"] = False
        expect(edit, expected, f"cube {slot} binding")


def reference(lengths):
    return [[slot, face, 1, 1] for slot, length in enumerate(lengths) for face in range(length)]


def blocks(items, effective, lengths=TWO.lengths):
    """An instance may finish early only at the very end of the available prefix."""
    check(len(array(items, "list")) == effective, "list length")
    seen = set()
    start = 0
    while start < effective:
        slot = uint(array(items[start], f"list[{start}]")[0], f"list[{start}] slot")
        check(slot < len(lengths) and slot not in seen, f"block at {start}")
        seen.add(slot)
        count = min(lengths[slot], effective-start)
        check(count > 0, f"empty block for slot {slot} at list[{start}]")
        for face in range(count):
            expect(items[start+face], [slot, face, 1, 1], f"list[{start+face}]")
        start += count
    if effective == sum(lengths):
        check(sorted(items) == reference(lengths), "full membership")


def consumer(index, item, value, edit, mesh, case):
    slot, face, generation, geometry_generation = item
    at = f"checks[{index}]"
    check(edit["id"][1:] == [slot, generation] and
          edit["geometry"][1:] == [case.mesh(slot), geometry_generation], at+" binding")
    first, count, default = mesh["sections"][face]
    material = edit["override"] if face == 1 and edit["override"] is not None else default
    indices = mesh["indices"][3*first:3*first+3]
    local = mesh["positions"][indices[0]] + bits(1)
    words = array(value["world"], at+" world")
    check(len(words) == 4, at+" world length")
    for word in words:
        uint(word, at+" world")
    expect(value, dict(status=1, instance=edit["id"][1:], geometry=edit["geometry"][1:],
                       section=face, map=sum(case.lengths[:slot])+face, material=material[1:],
                       range=[first, count], indices=indices, local=local, world=words),
           at+" attributes")
    matrix, point, world = map(floats, (edit["transform"], local, words))
    check(world[3] == 1 and all(
        abs(world[r] - sum(matrix[c*4+r]*point[c] for c in range(4))) <= WORLD_ATOL
        for r in range(3)), at+" transform")


def verify_result(data, pub, capacity, detailed, case=TWO):
    n = pub["sequence"]
    result = pub["result"]
    expect(result["run"], data["run"], "Work origin run")
    expect(result["publication"], [data["scene"], n, pub["revision"], pub["point"]],
           "Work origin publication")
    expect(result["detailed"], detailed, "Work inspection")
    expect(result["culling"], case.outside, "Work culling")
    expect(result["capacity"], capacity, "Work capacity")
    expect(result["mapCapacity"], case.maps, "Work map capacity")
    effective = min(case.demand, capacity)
    dropped = case.demand - effective
    expect(result["statistics"], dict(sequence=n, tested=case.tested, passed=len(case.passed),
           requested=case.demand, effective=effective, dropped=dropped, overflow=int(dropped > 0),
           invalidInputs=0, numericFallbacks=0, invalidWorkItems=0), f"view {n} counters")
    if not detailed:
        check(not {"list", "checks", "fixed"}.intersection(result), "statistics payload")
        return None
    # Culling keeps the original map addresses and instance slots, even if
    # the first surviving instance is not slot zero.
    fixed = [item if item[0] in case.passing_slots else EMPTY_ITEM
             for item in reference(case.lengths)]
    expect(result["fixed"], fixed+[EMPTY_ITEM]*(case.maps-len(fixed)), "fixed map")
    items = array(result["list"], "list")
    checks = array(result["checks"], "checks")
    check(len(items) == capacity, "list length")
    check(len(checks) == capacity, "check length")
    prefix = items[:effective]
    blocks(prefix, effective, tuple(n if i in case.passing_slots else 0
                                    for i, n in enumerate(case.lengths)))
    expect(items[effective:], [EMPTY_ITEM]*(capacity-effective), "list tail")
    expect(checks[effective:], [EMPTY_CHECK]*(capacity-effective), "check tail")
    for i, item in enumerate(prefix):
        slot = item[0]
        consumer(i, item, checks[i], data["edits"][slot], data["meshes"][case.mesh(slot)], case)
    return prefix


def direct(root, case):
    # Pixel-centre rays in each cube's unscaled local frame. Skip a narrow
    # band near silhouettes and face seams where raster snapping can differ.
    pixels = (root / "color.rgba").read_bytes()
    width = 64
    check(len(pixels) == width*width*4, "output extent")
    # Rejected centres have x >= 7. Disabled and empty scenes also clear to blue.
    if not case.passed:
        check(pixels == BLUE*(width*width), "clear image")
        return
    colors = set()
    for y in range(width):
        for x in range(width):
            dx, dy = (2*x+1)/width-1, 1-(2*y+1)/width
            color = BLUE
            stable = True
            for slot, origin in enumerate(case.origins):
                half = .1875 if case.mesh(slot) else .25
                angle = YAW[slot]
                c, s = math.cos(angle), math.sin(angle)
                rays = ((-origin*c-2*s, dx*c+s), (0, dy),
                        (2*c-origin*s, dx*s-c))
                spans = [sorted(((-half-o)/v, (half-o)/v)) for o, v in rays]
                near, second, _ = sorted((p[0] for p in spans), reverse=True)
                far = min(p[1] for p in spans)
                if abs(near-far) < .003 or abs(near-second) < .003:
                    stable = False
                if near <= far:
                    green = slot == 1 and near == spans[0][0] and rays[0][1] > 0
                    color = GREEN if green else RED
            if stable:
                start = 4*(width*y+x)
                check(pixels[start:start+4] == color, f"direct pixel {x},{y}")
                colors.add(color)
    expected = {RED, GREEN, BLUE} if 1 in case.passing_slots else {RED, BLUE}
    check(colors == expected, "direct sample coverage")


def mesh_resources(record, origin, order, arguments):
    """Join the command projection to the resource table and final contents of this graph."""
    proof = record.get("meshResources")
    check(type(proof) is dict, "missing Mesh graph resources")
    expect(proof.get("origin"), origin, "Mesh graph resources.origin")
    expect(proof.get("point"), record["point"], "Mesh graph resources.point")
    names = array(proof.get("names"), "graph resource names")
    check(proof.keys() == {"origin", "point", "names", "buffers"}, "Mesh graph resource fields")
    check(all(type(n) is str for n in names) and names.count("Visibility") == 1,
          "missing visibility resource table")
    header, indirect = "Mesh draw header", "Mesh arguments"
    for role in (header, indirect):
        expect(names.count(role), int(arguments is not None), role+" count")
    buffers = {}
    if arguments is not None:
        # Both transients are fully defined once. Only the three-word argument record
        # may drive the draw. The four-word header feeds both shader stages as an SRV.
        writer = order["Finalize mesh draw"]
        raster = order["Mesh visibility"]
        resolve = order["Resolve visibility"]
        buffers[header] = dict(resource=names.index(header), sizeBytes=DRAW_HEADER_BYTES,
                               usage="uav-srv", producer=writer, version=1, range=[0, DRAW_HEADER_BYTES],
                               reads=[{"pass": raster, "usage": "mesh-srv"},
                                      {"pass": resolve, "usage": "fragment-srv"}])
        buffers[indirect] = dict(resource=names.index(indirect), sizeBytes=ARGUMENT_BYTES,
                                 usage="uav-indirect", producer=writer, version=1,
                                 range=[0, ARGUMENT_BYTES],
                                 reads=[{"pass": raster, "usage": "indirect-argument",
                                         "access": INDIRECT_ACCESS}])
        expect(arguments, [names.index(indirect), 1], "graph argument identity")
    expect(proof["buffers"], buffers, "Mesh graph resources.buffers")


def execution(pub, detailed, capacity, busy, case=TWO, *, updates=None, geometry_bytes=16*1024,
              mesh_origin=None, legacy_projection=False):
    """Check this plan's compute/copy projection and optional Mesh command stream."""
    record = pub["execution"]
    check(type(record) is dict, "missing execution projection")
    expected_fields = {"point", "passes"}
    mesh = mesh_origin is not None
    if mesh:
        expected_fields.update(("schemaVersion", "origin"))
        expect(record.get("schemaVersion"), 1 if legacy_projection else 2, "execution schemaVersion")
        expect(record.get("origin"), mesh_origin, "execution origin")
        if not legacy_projection:
            expected_fields.add("meshResources")
    check(record.keys() == expected_fields, "execution fields")
    expect(record["point"], pub["point"], "execution point")
    draw = bool(mesh and capacity and case.tested)
    graphics = {}
    if mesh:
        graphics = {"Mesh visibility": [], "Resolve visibility": []}
        if draw:
            graphics["Resolve visibility"] = [dict(kind="draw", name="Resolve visibility",
                                                    vertices=[0, 3], instances=[0, 1])]
    passes = array(record["passes"], "execution passes")
    dispatches = {}
    copies = {}
    dependencies = {}

    def dispatch(name, *inputs, command=None, groups=1):
        dispatches[name] = [[command or name, [groups, 1, 1]]]
        dependencies[name] = inputs

    def groups(count):
        threads = 64  # Both Work and table kernels.
        return (count + threads - 1)//threads

    tables = []
    if updates is not None:
        expect(len(array(updates, "scene updates")), 4, "table count")
    if pub["sequence"] == 1 or updates is not None:
        for i, table in enumerate(("instances", "geometries", "materials", "material maps")):
            clear = f"Clear scene table ({table})"
            scatter = f"Scatter scene table ({table})"
            initial = pub["sequence"] == 1
            if initial:
                dispatch(clear, command="Clear scene table",
                         groups=groups(case.maps) if table == "material maps" else 1)
            count = (uint(updates[i], "updates") if updates is not None
                     else int(bool(case.origins) or table in ("geometries", "materials")))
            if count:
                dispatch(scatter, *([clear] if initial else []),
                         command="Scatter scene table", groups=groups(count))
                tables.append(scatter)
            elif initial:
                tables.append(clear)
        if pub["sequence"] == 1 and case.tested:
            # 16 bytes per clear record, 64 threads per group.
            dispatch("Clear geometry", groups=geometry_bytes//(16*64))
            copies["Upload geometry"] = "Clear geometry"

    dispatch("Clear compact work", groups=groups(max(capacity, 1)))
    dispatch("Append work", "Clear compact work", *tables)
    dispatch("Finalize work", "Append work")
    if draw:
        dispatch("Clear mesh groups")
        dispatch("Expand mesh groups", "Clear mesh groups", "Finalize work", "Upload geometry")
        dispatch("Finalize mesh draw", "Expand mesh groups")
        dependencies["Mesh visibility"] = ["Finalize mesh draw"]
        dependencies["Resolve visibility"] = ["Mesh visibility"]
    diagnostics = "Append work"
    if detailed:
        dispatch("Clear fixed work", groups=groups(case.maps))
        dispatch("Build fixed work", "Clear fixed work", *tables)
        if capacity:
            dispatch("Clear work checks", groups=groups(capacity))
            # No enabled draw means there is no geometry source. GPU rejection
            # still executes the consumer, even when its effective count is zero.
            if case.tested:
                geometry = ["Upload geometry"] if pub["sequence"] == 1 else []
                dispatch("Consume work", "Clear work checks", "Append work", "Finalize work",
                         *geometry, groups=groups(capacity))
                diagnostics = "Consume work"

    # Copies read each resource's final writer. Consuming the list and bucket
    # does not modify them. Diagnostics change hands only when consumption runs.
    if not busy:
        if detailed and capacity:
            copies["Copy work checks"] = "Consume work" if case.tested else "Clear work checks"
            copies["Copy compact work"] = "Append work"
        if detailed:
            copies["Copy fixed work"] = "Build fixed work"
        copies["Copy work counts"] = "Append work"
        copies["Copy work bucket"] = "Finalize work"
        copies["Copy work diagnostics"] = diagnostics

    order = {}
    arguments = None
    previous = -1
    for p in passes:
        name = p["name"]
        check(type(name) is str and (name in dispatches or name in copies or name in graphics),
              f"unexpected pass {name!r}")
        check(name not in order, f"duplicate pass {name}")
        index = uint(p["index"], name+" index")
        check(index > previous, "pass order")
        previous = order[name] = index
        if not mesh:
            expect(p, dict(index=index, name=name, copy=name in copies,
                           dispatches=dispatches.get(name, [])), name+" dispatches")
            continue
        kind = "graphics" if name in graphics else "copy" if name in copies else "compute"
        expected = dict(index=index, name=name, kind=kind)
        if name == "Finalize mesh draw":
            resource, _ = array(p["arguments"], "finalizer arguments")
            # The dedicated indirect buffer is a transient with a single full write.
            arguments = [uint(resource, "argument resource"), 1]
            expected["arguments"] = arguments
        if name == "Mesh visibility" and draw:
            check(arguments is not None, "draw before finalizer")
            graphics[name] = [dict(kind="mesh-indirect", name="Draw mesh visibility",
                                   access=INDIRECT_ACCESS, producer=order["Finalize mesh draw"],
                                   resource=arguments[0], version=arguments[1],
                                   offsetBytes=0, sizeBytes=ARGUMENT_BYTES)]
        expected["commands"] = graphics.get(name, [
            dict(kind="dispatch", name=cmd, groups=g) for cmd, g in dispatches.get(name, [])])
        expect(p, expected, name+" recording")
    missing = (dispatches.keys() | copies.keys() | graphics.keys()) - order.keys()
    check(not missing, f"Work dispatch or copy coverage: {sorted(missing)}")
    if mesh and not legacy_projection:
        mesh_resources(record, mesh_origin, order, arguments)
    for name, inputs in dependencies.items():
        for source in inputs:
            check(order[source] < order[name], f"{name} before {source}")
    for name, source in copies.items():
        check(order[source] < order[name], f"{name} before {source}")


def schedule(data, mode, capacity, budget, case=TWO, *, mesh=None, legacy_projection=False):
    size = len(case.origins)
    revision = 4 + size  # Two materials and two geometries before the first creation.
    observed = mode != "plain"
    detailed = mode == "capture"
    pair = budget is not None
    if mesh is None:
        check("mesh" not in data, "unexpected Mesh request")
    else:
        check(case.name in ("empty", "outside") and case.outside and not pair, "Mesh plan")
        experiment = mesh["experimentalCapacity"]
        normalized = case.maps if experiment is None else uint(experiment, "Mesh capacity")
        check(normalized <= case.maps and (not observed or normalized == capacity),
              "Mesh capacity mismatch")
        expect(data["mesh"], dict(schemaVersion=1, frustumCulling=True,
                                  experimentalCapacity=experiment), "Mesh request")
    check(mode in ("plain", "statistics", "capture") and data["capture"] is observed and
          (not pair or detailed), "mode")
    if observed:
        check(uint(capacity, "capacity") <= case.maps, "capacity")
    else:
        check(capacity is None and "admissions" not in data, "unexpected Work request")
    purposes = ("first", "second", "recovered") if pair else ("view",)
    pubs = array(data["publications"], "publications")
    attempts = array(data["attempts"], "attempts")
    expect(data["closed"], True, "closed")
    check(len(pubs) == len(attempts) == len(purposes), "incomplete schedule")
    points = [uint(p["point"], "publication point", 64) for p in pubs]
    check(points == sorted(set(points)) and points[0] > 0, "completion order")
    expect(data["completed"], points, "completion")
    drains = [drain_record("pair", 2, points[1], size, 2)] if pair else []
    drains.append(drain_record("finish", len(pubs), points[-1], size, len(pubs)))
    expect(data["drained"], drains, "settlement")
    out = data["output"]
    source = 2 if pair else 1
    check(uint(out["point"], "output point", 64) > points[-1], "output order")
    check(uint(out["pitch"], "output pitch", 64) >= 64*4, "output pitch")
    expect(out, dict(status="complete", file="written", point=out["point"], source=source,
                     producer=points[source-1], color=pubs[source-1]["color"], pitch=out["pitch"]),
           "direct output")
    required = 48 + (16*case.maps + 112*capacity if detailed else 0)
    limit = uint(budget, "budget", 64) if pair else 16*1024*1024
    if pair:
        expect(data["pairFits"], 2*required <= limit, "pair preflight")
    else:
        check("pairFits" not in data, "unexpected pair preflight")
    check(limit >= required, "budget below one observation")
    admissions = array(data.get("admissions", []), "admissions")
    check(len(admissions) == (len(pubs) if observed else 0), "preflight count")
    previous = 0
    for n, (attempt, pub, purpose) in enumerate(zip(attempts, pubs, purposes), 1):
        op = uint(attempt["operation"], "operation", 64)
        check(op > previous, "operation order")
        expect(attempt, dict(tick=1, purpose=purpose, desired=size, accepted=size, revision=revision,
               after=n-1, operation=op, result="submitted", sequence=n), f"attempt {n}")
        first = n == 1
        counts = [size, 2, 2, sum(case.lengths)] if first else [0]*4
        uploads = len({case.mesh(i) for i in range(case.tested)}) if first else 0
        check(uint(pub["color"], "color", 64) > 0, "color revision")
        expected = dict(sequence=n, revision=revision, throughEdit=size, size=size,
                        draws=sum(case.lengths) if case.enabled else 0, triangles=12*case.tested,
                        counts=counts, bytes=sum(a*b for a, b in zip(counts, (112, 64, 48, 32))),
                        geometryUploads=uploads, streamBytes=432*uploads)
        if mesh is None:
            check("mesh" not in pub, "unexpected Mesh receipt")
        else:
            candidates = sum(case.lengths)
            expected.update(draws=0, triangles=0, mesh=dict(
                capacity=normalized, frustumCulling=True, mayTruncate=normalized < candidates,
                indirectDraws=int(bool(normalized and candidates))))
        for k, v in expected.items():
            expect(pub[k], v, f"view {n} {k}")
        busy = n == 2 and 2*required > limit
        if observed:
            graph, submission = array(pub["graph"], "graph")
            check(op < uint(graph, "graph", 64) < uint(submission, "submission", 64), "graph order")
            origin = None if mesh is None else dict(execution=[data["run"], op, graph, submission],
                                                     publication=[data["scene"], n, revision])
            execution(pub, detailed, capacity, busy, case, mesh_origin=origin,
                      legacy_projection=legacy_projection)
            previous = submission
            groups = int(n == 2)
            expect(admissions[n-1], dict(after=n-1, capacity=capacity, required=required,
                   budget=limit, maxGroups=2, bytes=required*groups, groups=groups, busy=busy),
                   f"view {n} admission")
        else:
            check("execution" not in pub and "graph" not in pub, "unexpected graph")
        state = ("budget-full" if busy else "available") if observed else "not-selected"
        check(pub["work"] == state, f"view {n} expected {state}, got {pub['work']}")
        if state == "available":
            expect(pub["deliveredAfter"], 2 if pair and n <= 2 else n, "deliveredAfter")
            expect(pub["worldToClip"], bits(1,0,0,0, 0,1,0,0, 0,0,0,-1, 0,-.26,.1,2),
                   "worldToClip")
            expect(pub["worldToView"], bits(1,0,0,0, 0,1,0,0, 0,0,1,0, 0,-.26,-2,1),
                   "worldToView")
            yield verify_result(data, pub, capacity, detailed, case)
        else:
            check(not {"result", "worldToClip", "worldToView", "deliveredAfter"}.intersection(pub),
                  "spurious delivery")
            yield None


def snapshot(view, data, pub, items, case=TWO):
    n = pub["sequence"]
    at = f"view {n}"
    scene, work = view["scene"], view["work"]
    graph, submission = pub["graph"]
    primary = dict(run=str(data["run"]), operation=str(data["attempts"][n-1]["operation"]),
                   point=str(pub["point"]), graph=str(graph), submission=str(submission))
    publication = dict(scene=str(data["scene"]), revision=str(pub["revision"]), sequence=str(n))
    expect(view["primary"]["id"], primary, at+" snapshot identity")
    expect(view["publication"], publication, at+" publication")
    expect(scene["primary"], primary, at+" scene identity")
    expect(scene["publication"], publication, at+" scene publication")
    expect(view["color"], str(pub["color"]), at+" color")
    expect(scene["uploadBytes"], str(pub["bytes"]), at+" uploadBytes")
    expect(scene["uploadCounts"], list(map(str, pub["counts"])), at+" uploadCounts")
    if data["output"]["source"] == n:
        out = view["output"]
        expect(out["producer"], primary, at+" producer")
        expect(out["color"], view["color"], at+" output color")
        check(view["presentation"] == "offscreen" and
              decimal(out["id"]["point"], "output point") == data["output"]["point"] and
              out["id"]["operation"] == primary["operation"] and
              out["id"]["run"] == primary["run"], at+" output")
        # The schedule already orders all primaries. Compare the sole output
        # against every primary in this Run, including later views and Work gaps.
        for index, field in enumerate(("graph", "submission")):
            value = decimal(out["id"][field], at+" output "+field)
            for other in data["publications"]:
                check(value != other["graph"][index],
                      f"{at} output {field} reuses view {other['sequence']} primary {field}")
    else:
        check(view["output"] is None and view["presentation"] == "none", at+" extra output")
    expect(scene["inputs"], "available" if case.origins else "not-selected", at+" input status")
    geometry = case.mesh(1)
    if case.origins:
        binding = dict(instance=key(1), section=1, geometry=key(geometry), defaultMaterial=key(0),
                       overrideMaterial=key(1), effectiveMaterial=key(1))
        upload = dict(material=key(1), revision="6", sizeBytes="32", slot=7) if n == 1 else None
        expect(scene["section"], dict(binding=binding, mapSlot=7, rasterEnabled=case.enabled,
               objectToWorld=data["edits"][1]["transform"], firstTriangle=2, triangleCount=2,
               indices=[4, 5, 6], position=positions(.75 if geometry else 1)[4],
               linearRgba=bits(0, 1, 0, 1), upload=upload), at+" B1 inputs")
    else:
        expect(scene["section"], None, at+" empty scene")
    counts = None if items is None else dict(requested=case.demand, effective=len(items),
                                              primary=primary, publication=publication)
    expect(work, dict(state=pub["work"], first=0, limit=len(items or []), counts=counts,
                      payload="available" if items else "absent", items=items or None),
           at+" snapshot Work")
    results = scene["results"]
    expect(results["counts"], None if items is None else
           [case.tested, len(case.passed), case.demand, 0], at+" snapshot counts")
    selected = [1, 1, 1, 1]
    if items and selected in items:
        i = items.index(selected)
        actual = pub["result"]["checks"][i]
        expect(results["check"], dict(listIndex=i, instance=key(1), geometry=key(geometry),
               material=key(1), section=1, mapSlot=7, firstTriangle=2, triangleCount=2,
               indices=[4, 5, 6], localPosition=actual["local"], worldPosition=actual["world"]),
               at+" B1 consumption")
    else:
        check(results["check"] is None, at+" B1 outside the prefix")


def early_snapshot(early, view):
    check(early["output"] is None and early["presentation"] == "none" and
          decimal(early["cutoff"], "early cutoff") < decimal(view["cutoff"], "final cutoff"),
          "early inputs")
    expect(early["work"], dict(state="pending", first=0, limit=0, counts=None,
           payload="absent", items=None), "early Work")
    for k in ("primary", "publication", "color", "dictionary"):
        expect(early[k], view[k], "early "+k)
    pending = dict(before=None, after=None, check=None, counts=None)
    expect(early["scene"], dict(view["scene"], results=pending), "early scene")


def verify(root, mode, capacity=None, budget=None, reader=None, case=TWO):
    data = json.loads((root / "replay.json").read_bytes())
    recipe = "two-cubes" if case.name in ("uneven", "disabled") else case.name
    reference = Path(__file__).resolve().parents[1] / "recipes" / (recipe+".txt")
    check((root / "recipe.txt").read_text() == reference.read_text(), "recording")
    frozen(data, case)
    lists = list(schedule(data, mode, capacity, budget, case))
    direct(root, case)
    expected = set()
    if mode == "capture":
        expected = {"early", *(f"view-{i+1}" for i in range(len(lists)))}
    check({p.name for p in root.iterdir() if p.name == "early" or p.name.startswith("view-")}
          == expected, "missing or extra snapshots")
    views = []
    for pub, items in zip(data["publications"], lists):
        n = pub["sequence"]
        if mode == "capture":
            view = read(reader, root / f"view-{n}")["execution"]
            snapshot(view, data, pub, items, case)
            if n == 1:
                early = read(reader, root / "early")["execution"]
                early_snapshot(early, view)
        summary = dict(sequence=n, state=pub["work"], point=pub["point"])
        if case != TWO and "execution" in pub:
            # The graph projection has already been checked against the capacity plan.
            summary["consumeGroups"] = [groups for p in pub["execution"]["passes"]
                                        for name, groups in p["dispatches"] if name == "Consume work"]
        if "result" in pub:
            summary["statistics"] = pub["result"]["statistics"]
        if items is not None:
            summary["consumed"] = [f"{chr(ord('A')+slot)}{face}" for slot, face, _, _ in items]
        if items is not None and case.origins:
            selected = view["scene"]["section"]
            index = summary["consumed"].index("B1") if "B1" in summary["consumed"] else None
            summary["B1"] = dict(object=data["edits"][1]["object"], binding=selected["binding"],
                                 mapSlot=selected["mapSlot"], listIndex=index,
                                 check=pub["result"]["checks"][index] if index is not None else None)
        views.append(summary)
    report = dict(run=str(data["run"]), scene=str(data["scene"]), mode=mode, capacity=capacity,
                  geometryVersion=version(data["meshes"][0]), budget=budget, views=views)
    if case != TWO:
        report.update(plan=case.name, meshVersions=[version(m) for m in data["meshes"]])
    return report


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("root", type=Path)
    parser.add_argument("mode", choices=("plain", "capture", "statistics"))
    parser.add_argument("capacity", type=int, nargs="?")
    parser.add_argument("--case", choices=CASES, default=TWO.name)
    parser.add_argument("--budget", type=int, help="two outstanding views followed by recovery")
    parser.add_argument("--reader", type=Path, help="trusted capture-reader.pyz")
    args = parser.parse_args()
    if args.mode == "capture" and not args.reader:
        parser.error("Supply a trusted capture-reader.pyz")
    try:
        report = verify(args.root, args.mode, args.capacity, args.budget, args.reader,
                        CASES[args.case])
    except (ValueError, TypeError, KeyError, IndexError, OSError, struct.error) as error:
        sys.exit(f"Verification failed: {error}")
    print(json.dumps(report))
    sys.exit(3 if any(v["state"] == "budget-full" for v in report["views"]) else 0)
