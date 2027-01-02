"""CPU-only visibility fixtures. Render synthetic IDs by edge tests and verify them with rays."""

import argparse
from copy import deepcopy
import hashlib
import json
from pathlib import Path
import struct
import sys

sys.path.insert(0, str(Path(__file__).resolve().parent))
from draw_reference import RUNS, SCENES, Workload, frozen, recording, schedule
from visibility_reference import (BLUE, GREEN, RED, FACES, SIZE, ROW, MAX_GROUPS, MAX_DISPATCH,
                                  THREADS, check, color, compare_pixels, compare_visibility,
                                  decode, encode, expect, expected_hits, geometry, grid,
                                  intersections, preflight, stable_mask, verify_work)


CUBES = ((2,)*FACES, (2,)*FACES)
MAPS = 2*FACES
ALL = set(range(SIZE*SIZE))
# Left face, occlusion change, lost silhouette and retained material override.
CENTERS = (22, 38, 40, 45)
REJECTED = {}


def reject(label, field, invalid, recover):
    try:
        invalid()
    except ValueError as error:
        check(field in str(error), f"{label} rejected elsewhere: {error}")
        check(label not in REJECTED, "duplicate control")
        REJECTED[label] = str(error)
    else:
        raise ValueError(f"accepted {label}")
    recover()


def damage(label, field, sample, change, verify):
    bad = deepcopy(sample)
    change(bad)
    reject(label, field, lambda: verify(bad), lambda: verify(sample))


def make_work(sizes, order, capacity, reverse=False):
    """Simulate whole-instance reservations. Expansion can run in the opposite order."""
    requested = [[s, i, 1, 1] for s in order for i in range(len(sizes[s]))]
    return expand(sizes, requested[:capacity], len(requested), capacity, reverse)


def expand(sizes, prefix, demand, capacity, reverse=False):
    """Simulate expansion from a supplied prefix, preserving every original list index."""
    dropped = demand-len(prefix)
    table = []
    indices = list(range(len(prefix)))
    if reverse:
        indices.reverse()
    for i in indices:
        slot, face, _, _ = prefix[i]
        for start in range(0, sizes[slot][face], 16):
            table.append([i, start, min(16, sizes[slot][face]-start), 0])
    count = len(table)
    storage = sum((n+15)//16 for row in sizes for n in row) if capacity else 0
    # All allocated fixture tables fit in one row.
    return dict(bucket=[demand, len(prefix), dropped, int(bool(dropped))],
                items=prefix + [[0]*4 for _ in range(capacity-len(prefix))],
                count=count, groups=table + [[0]*4 for _ in range(storage-count)],
                commands=[[count, 1, 1]] if storage else [])


def raster(triangles, work):
    """A separate triangle rasterizer writes little-endian IDs and base color."""
    depth = [0.]*(SIZE*SIZE)
    vb = bytearray(b"\xff"*(SIZE*SIZE*4))
    image = bytearray(BLUE*(SIZE*SIZE))

    def edge(a, b, x, y):
        return (b[0]-a[0])*(y-a[1]) - (b[1]-a[1])*(x-a[0])

    for g, (index, offset, count, _) in enumerate(work["groups"][:work["count"]]):
        slot, face, _, _ = work["items"][index]
        for local in range(count):
            tri = triangles[slot, face, offset+local]
            a, b, c = [(SIZE*(w+x)/(2*w), SIZE*(w-y)/(2*w), 1/w) for x, y, w in tri.corners]
            area = edge(a, b, *c[:2])
            if not area:
                continue
            for y in range(SIZE):
                for x in range(SIZE):
                    u = edge(b, c, x+.5, y+.5)/area
                    v = edge(c, a, x+.5, y+.5)/area
                    w = 1-u-v
                    if min(u, v, w) < 0:
                        continue
                    z = u*a[2]+v*b[2]+w*c[2]
                    i = y*SIZE+x
                    if z > depth[i]:
                        depth[i] = z
                        vb[4*i:4*i+4] = struct.pack("<I", g*128+local)
                        image[4*i:4*i+4] = GREEN if (slot, face) == (1, 1) else RED
    return bytes(vb), bytes(image)


def pixel(x):
    return 32*SIZE+x


def sample(image, x):
    i = 4*pixel(x)
    return image[i:i+4]


def check_cubes(work, passing, capacity):
    return verify_work(CUBES, passing, capacity, work, maps=MAPS, budget=MAPS, limited=True)


def describe(hits):
    return [hits[pixel(x)] for x in CENTERS]


def scene_views(scene, replay=None):
    origins, passing = SCENES[scene]
    case = Workload("outside", origins, outside=True, in_frustum=passing)
    triangles, slots = geometry(case, replay)
    rays = intersections(triangles.values())
    # The right experiment fixes one common mask over every edge, including hidden diagonals.
    mask = stable_mask(triangles.values(), None if scene == "right" else expected_hits(rays))
    check(all(pixel(x) in mask for x in CENTERS), "unstable probe")
    return triangles, slots, mask, rays


def experiment(view, capacity, order, reverse=False):
    triangles, passing, mask, rays = view
    # Derive the expected membership from the requested experiment before generating any tables.
    check(sorted(order) == passing, "reservation order")
    retained = [(s, face) for s in order for face in range(FACES)][:capacity]
    wanted = expected_hits(rays, set(retained))
    work = make_work(CUBES, order, capacity, reverse)
    prefix = check_cubes(work, passing, capacity)
    check([tuple(row[:2]) for row in prefix] == retained, "reservation prefix")
    buffer, image = raster(triangles, work)
    compare_pixels(image, wanted, ALL)
    compare_visibility(buffer, work, wanted, ALL)
    return work, buffer, image, wanted


def fixed_views(views):
    rows = {}
    for name, scene, capacity in RUNS:
        if capacity is None:
            continue
        view = views[scene]
        work, vb, image, wanted = experiment(view, capacity, view[1])
        direct = expected_hits(view[3])
        rows[name] = dict(bucket=work["bucket"], commands=work["commands"],
                          direct=describe(direct), limited=describe(wanted),
                          image=hashlib.sha256(image).hexdigest(), vb=hashlib.sha256(vb).hexdigest())
        if scene == "both":
            experiment(view, capacity, [1, 0], reverse=True)
    expect(rows["restore"], rows["full"], "full recovery")
    expect(rows["empty"]["commands"], [[0, 1, 1]], "all culled")
    expect(rows["zero"]["commands"], [], "no capacity")
    check(rows["zero"]["direct"] == rows["full"]["limited"], "direct clipped")
    return rows


def discriminating_pair(views):
    _, _, mask, _ = views["right"]
    full, cut, restored = [experiment(views["right"], c, [1]) for c in (12, 2, 12)]
    check(full == restored, "right recovery")
    _, full_vb, image, before = full
    work, vb, clipped, after = cut
    expect(work["bucket"], [6, 2, 4, 1], "right counts")
    expect([h.triangle if h else None for h in describe(before)], [None, 11, 10, 3], "full hits")
    expect([h.triangle if h else None for h in describe(after)], [None, 0, None, 3], "cut hits")
    expect([sample(clipped, x) for x in CENTERS], [BLUE, RED, BLUE, GREEN], "cut pixels")

    def differences(indices):
        changed = sum(color(before[i]) != color(after[i]) for i in indices)
        return [changed, sum(before[i] != after[i] for i in indices)-changed]

    expect(differences(ALL), [38, 32], "all centers")
    expect([len(mask), *differences(mask)], [4073, 31, 29], "common mask")
    reject("full as cut", "pixel 40,32 expected 0000ffff got ff0000ff",
           lambda: compare_pixels(image, after, mask), lambda: compare_pixels(clipped, after, mask))
    reject("cut as restored", "pixel 40,32", lambda: compare_pixels(clipped, before, mask),
           lambda: compare_pixels(image, before, mask))
    # A single old B0 code is in range even in the restored frame. Keep all colors unchanged.
    previous = bytearray(full_vb)
    previous[4*pixel(38):4*pixel(38)+4] = sample(vb, 38)
    reject("old face after restore", "identity 38,32",
           lambda: compare_visibility(bytes(previous), full[0], before, mask),
           lambda: compare_visibility(full_vb, full[0], before, mask))
    # Keep the histogram and all fixed probes unchanged.
    wrong_image = bytearray(clipped)
    a, b = next(i for i in sorted(mask) if after[i] and i//SIZE != 32), 0
    wrong_image[4*a:4*a+4], wrong_image[4*b:4*b+4] = clipped[4*b:4*b+4], clipped[4*a:4*a+4]
    reject("same totals", "pixel 0,0", lambda: compare_pixels(wrong_image, after, mask),
           lambda: compare_pixels(clipped, after, mask))
    # Another legal red triangle gives the same RGBA at the same point.
    wrong = bytearray(vb)
    wrong[4*pixel(38):4*pixel(38)+4] = encode(0, 1)
    reject("same red", "identity 38,32",
           lambda: compare_visibility(bytes(wrong), work, after, mask),
           lambda: compare_visibility(vb, work, after, mask))
    reject("stale visibility", "group outside", lambda: compare_visibility(
           full_vb, work, after, mask), lambda: compare_visibility(vb, work, after, mask))
    left = [experiment(views["left"], c, [0]) for c in (12, 2)]
    check(left[0][2] == left[1][2], "left blind spot")
    compare_pixels(left[0][2], left[1][3], ALL)
    return dict(mask=len(mask), changes=differences(mask), allChanges=differences(ALL),
                leftEqual=True, full=describe(before), cut=describe(after))


def reordered(views):
    view = views["both"]
    first = experiment(view, 8, [0, 1])
    flipped = experiment(view, 8, [0, 1], True)
    other = experiment(view, 8, [1, 0])
    expect(first[0]["bucket"], [12, 8, 4, 1], "cut")
    check(first[2:] == flipped[2:] and first[1] != flipped[1], "group permutation")
    check(first[2] != other[2], "reservation order did not change the image")
    expect(sample(first[1], 45), bytes([129, 3, 0, 0]), "group seven")
    expect(sample(flipped[1], 45), bytes([1, 0, 0, 0]), "group zero")
    for (work, vb, _, hits), index in zip((first, flipped, other), (7, 7, 1)):
        check(decode(sample(vb, 45), work["count"], work["groups"]) == (index, 1), "B1 local")
        check(hits[pixel(45)] == (1, 1, 3, 7, 1), "B1 mapping")
    reject("previous group table", "identity", lambda: compare_visibility(
           first[1], flipped[0], first[3], view[2]), lambda: compare_visibility(
           first[1], first[0], first[3], view[2]))
    for capacity in (0, 1, 5, 6, 7, 8, 11, 12):
        for order in ([0, 1], [1, 0]):
            check_cubes(make_work(CUBES, order, capacity), view[1], capacity)

def expansion():
    sizes = ((960,), (2,)*FACES)
    mixed = make_work(sizes, [0, 1], 7, True)

    def verify(work):
        verify_work(sizes, [0, 1], 7, work, maps=7, budget=66)

    verify(mixed)
    check(mixed["commands"] == [[66, 1, 1]] and
          sum(row[2] for row in mixed["groups"]) == 972, "sphere and cube")
    check(decode(encode(65, 15), 66, mixed["groups"]) == (0, 959), "last sphere triangle")
    alternate = make_work(sizes, [1, 0], 2)

    def reservation(budget):
        verify_work(sizes, [0, 1], 2, alternate, maps=7, budget=budget, limited=True)

    reservation(66)
    reject("only retained budget", "group budget", lambda: reservation(2), lambda: reservation(66))
    damage("duplicate group", "group owner", mixed,
           lambda w: w["groups"].__setitem__(1, w["groups"][0]), verify)
    damage("split run", "group[6][0]", mixed,
           lambda w: w["groups"].insert(6, w["groups"].pop(5)), verify)
    damage("wrong offset", "group[65]", mixed,
           lambda w: w["groups"][65].__setitem__(1, 0), verify)
    damage("short run", "group count", mixed, lambda w: w.update(count=65), verify)
    damage("stale arguments", "commands", mixed,
           lambda w: w.update(commands=[[7, 1, 1]]), verify)
    tail = make_work(((17,),), [0], 1)
    verify_work(((17,),), [0], 1, tail, maps=1, budget=2)
    expect(tail["groups"], [[0, 0, 16, 0], [0, 16, 1, 0]], "partial last group")
    # An empty world and two disabled slots both avoid recording any draw.
    for disabled in ((), ((), ())):
        empty = make_work(disabled, [], 8)
        verify_work(disabled, [], 8, empty, maps=12, budget=0)
        check(empty["commands"] == [], "no candidates")
    sparse = make_work(((), (2,)*FACES), [1], 8)
    verify_work(((), (2,)*FACES), [1], 8, sparse, maps=12, budget=6)
    check(sparse["items"][0] == [1, 0, 1, 1], "slot hole")
    positive = make_work(CUBES, [1], 12)

    def right(work):
        check_cubes(work, [1], 12)

    damage("old A", "empty block", positive,
           lambda w: w.update(items=make_work(CUBES, [0], 12)["items"]), right)
    damage("instance generation", "list[0]", positive, lambda w: w["items"][0].__setitem__(2, 2), right)
    damage("geometry generation", "list[0]", positive, lambda w: w["items"][0].__setitem__(3, 2), right)
    damage("tail", "list tail", positive, lambda w: w["items"][6].__setitem__(0, 1), right)
    damage("group tail", "group tail", positive, lambda w: w["groups"][6].__setitem__(2, 1), right)
    damage("invalid owner", "group owner", positive, lambda w: w["groups"][0].__setitem__(0, 6), right)
    cut = make_work(CUBES, [0, 1], 8)

    def both(work):
        check_cubes(work, [0, 1], 8)

    damage("four plus four", "list[4]", cut,
           lambda w: w["items"].__setitem__(slice(4, 8), [[1, i, 1, 1] for i in range(4)]), both)
    damage("false overflow", "bucket", cut, lambda w: w["bucket"].__setitem__(3, 0), both)
    damage("out of order", "list[0]", cut, lambda w: w["items"].reverse(), both)
    damage("work as args", "commands", cut, lambda w: w.update(commands=[w["bucket"]]), both)
    damage("no zero draw", "commands", make_work(CUBES, [], 6), lambda w: w.update(commands=[]),
           lambda w: check_cubes(w, [], 6))
    damage("draw without storage", "commands", make_work(CUBES, [0, 1], 0),
           lambda w: w.update(commands=[[0, 1, 1]]), lambda w: check_cubes(w, [0, 1], 0))


def sparse_dispatch():
    # Only the last slot contributes one section, one triangle and one group.
    def last(slots, compute_x, capacity=1):
        sizes = ((),)*(slots-1) + ((1,),)
        passing = [slots-1]
        work = make_work(sizes, passing, capacity)
        prefix = verify_work(sizes, passing, capacity, work, maps=1, budget=1,
                             limited=not capacity, compute_x=compute_x)
        expect(prefix, [[slots-1, 0, 1, 1]] if capacity else [], "last slot")

    # With X limited to one group both clears fit throughout. Only Append crosses the limit.
    last(64, 1)
    error = "instance dispatch needs 2 groups, limit 1"
    reject("sparse slots", error, lambda: last(65, 1), lambda: last(64, 1))
    last(65, 2)
    reject("zero capacity scan", error, lambda: last(65, 1, 0), lambda: last(64, 1, 0))
    # Cross each clear limit independently while the slot scan still fits.
    clear = "clear dispatch needs 2 groups, limit 1"
    reject("list clear", clear, lambda: preflight(65, 65, 1, 1, 1, instances=1, compute_x=1),
           lambda: preflight(64, 65, 1, 1, 1, instances=1, compute_x=1))
    reject("device clear", clear, lambda: preflight(1, 1, 1, 65, 65, instances=1, compute_x=1),
           lambda: preflight(1, 1, 1, 64, 64, instances=1, compute_x=1))


def limits():
    for count, dims in ((0, [0, 1, 1]), (1, [1, 1, 1]), (ROW-1, [ROW-1, 1, 1]),
                        (ROW, [ROW, 1, 1]), (ROW+1, [ROW, 2, 1]), (MAX_GROUPS, [ROW, 128, 1])):
        expect(grid(count), dims, "grid")
    # The last row's padding must never address the table.
    indices = [y*ROW+x for y in range(2) for x in range(ROW) if y*ROW+x < ROW+1]
    check(indices == list(range(ROW+1)), "row padding")
    check(struct.pack("<3I", *grid(ROW+1)).hex() == "008000000200000001000000", "argument bytes")
    end = THREADS*MAX_DISPATCH
    for name, error, invalid, valid in (
        ("instance maximum", "instance dispatch",
         lambda: preflight(1, 1, 1, 1, 1, instances=end+1, compute_x=MAX_DISPATCH+1),
         lambda: preflight(1, 1, 1, 1, 1, instances=end, compute_x=MAX_DISPATCH+1)),
        ("list bytes", "list byte range", lambda: preflight(12, 12, 12, 12, 12, instances=1, view_bytes=191),
         lambda: preflight(12, 12, 12, 12, 12, instances=1, view_bytes=192)),
        ("table bytes", "group byte range", lambda: preflight(7, 7, 7, 66, 66, instances=1, view_bytes=1055),
         lambda: preflight(7, 7, 7, 66, 66, instances=1, view_bytes=1056)),
        ("mesh maximum", "mesh record limit", lambda: grid(MAX_GROUPS+1), lambda: grid(MAX_GROUPS)),
        ("clear maximum", "clear dispatch", lambda: preflight(1, 1, 1, end+1, end+1, instances=1),
         lambda: preflight(1, 1, 1, end, end, instances=1)),
        ("padded maximum", "padded mesh grid", lambda: preflight(1, 1, 1, ROW+1, ROW+1, instances=1, total=ROW+1),
         lambda: preflight(1, 1, 1, ROW+1, ROW+1, instances=1, total=2*ROW)),
        ("axis", "mesh axis", lambda: preflight(1, 1, 1, ROW+1, ROW+1, instances=1, axes=(ROW, 1, 1)),
         lambda: preflight(1, 1, 1, ROW+1, ROW+1, instances=1, axes=(ROW, 2, 1))),
        ("product", "incomplete product", lambda: preflight(6, 12, 12, 12, 12, instances=1),
         lambda: preflight(12, 12, 12, 12, 12, instances=1)),
        ("over capacity", "capacity exceeds", lambda: preflight(13, 12, 12, 12, 12, instances=1),
         lambda: preflight(12, 12, 12, 12, 12, instances=1)),
        ("uint overflow", "unsigned", lambda: preflight(1 << 32, 12, 12, 12, 12, instances=1),
         lambda: preflight(12, 12, 12, 12, 12, instances=1)),
    ):
        reject(name, error, invalid, valid)


def encoding():
    # Model the component conversion in FP32. The byte-stream checks below use integer arithmetic.
    for channel in range(4):
        for value in range(256):
            raw = bytearray(b"\x11\x27\x53\xe9")
            raw[channel] = value
            normalized = struct.unpack("<4f", struct.pack("<4f", *(b/255 for b in raw)))
            scaled = struct.unpack("<4f", struct.pack("<4f", *(x*255 for x in normalized)))
            check(bytes(round(x) for x in scaled) == raw, "UNORM round trip")
    for group, local, raw in ((0, 0, "00000000"), (1, 15, "8f000000"), (2, 0, "00010000"),
                              (511, 15, "8fff0000"), (512, 0, "00000100"),
                              (131071, 15, "8fffff00"), (131072, 0, "00000001"),
                              (MAX_GROUPS-1, 15, "8fffff1f"), ((1 << 25)-1, 15, "8fffffff")):
        packed = encode(group, local)
        check(packed.hex() == raw, "byte carry")
        # Sparse decoder fixture avoids a multi-million element table.
        check(decode(packed, group+1, {group: [7, 32, 16, 0]}) == (7, 32+local), "packed lookup")
    check(decode(b"\xff"*4, 0, []) is None, "background")
    table = [[0, 0, 2, 0]]
    check(decode(bytes(4), 1, table) == (0, 0), "zero is valid")
    for code, field in ((2, "triangle"), (16, "triangle"), (127, "triangle"),
                        (128, "group"), (0xfffffffe, "group")):
        reject(f"bad ID {code}", field, lambda: decode(struct.pack("<I", code), 1, table),
               lambda: decode(bytes(4), 1, table))
    reject("group bits", "group field", lambda: encode(1 << 25, 0), lambda: encode(0, 0))
    reject("triangle bits", "local field", lambda: encode(0, 16), lambda: encode(0, 15))


def read_direct(folder, scene, capacity, view):
    """Read an existing Direct image and its separate same-index compute reference."""
    check((folder / "recipe.txt").read_bytes() == recording(scene), "recording")
    data = json.loads((folder / "replay.json").read_bytes())
    origins, passing = SCENES[scene]
    case = Workload("outside", origins, outside=True, in_frustum=passing)
    frozen(data, case)
    (items,) = schedule(data, "capture", capacity, None, case)
    triangles, slots = geometry(case, data)
    check((triangles, slots) == view[:2], "input geometry")
    mask, rays = view[2:]
    image = (folder / "color.rgba").read_bytes()
    compare_pixels(image, expected_hits(rays), mask)
    return case, data, items, image


def originals(root, views):
    """Read only existing Direct and Detailed records. Never run the host or an archive tool."""
    reports = {}
    for name, scene, capacity in RUNS:
        if capacity is None:
            continue
        case, data, items, _ = read_direct(root / name, scene, capacity, views[scene])
        reports[name] = dict(run=data["run"], items=items, stable=len(views[scene][2]))
        if name == "right":
            def validate(record):
                frozen(record, case)
                list(schedule(record, "capture", capacity, None, case))

            damage("same generation wrong mesh", "cube 1 binding.geometry", data,
                   lambda d: d["edits"][1]["geometry"].__setitem__(1, 1), validate)
            damage("material override", "attributes.material", data,
                   lambda d: d["publications"][0]["result"]["checks"][1].update(material=[0, 1]), validate)
            damage("wrong mapping", "attributes.map", data,
                   lambda d: d["publications"][0]["result"]["checks"][1].update(map=1), validate)
            damage("old publication", "origin publication", data,
                   lambda d: d["publications"][0]["result"]["publication"].__setitem__(2, 5), validate)
            damage("stale transform", "binding.transform", data,
                   lambda d: d["edits"][1]["transform"].__setitem__(12, 0), validate)
            damage("wrong owner", "origin run", data,
                   lambda d: d["publications"][0]["result"].update(run=reports["left"]["run"]), validate)
    check(len({row["run"] for row in reports.values()}) == len(reports), "reused run")
    return reports


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--runs", type=Path, help="optional original draw reference runs for one backend")
    parser.add_argument("--right-cut", type=Path, help="check a raw 64x64 linear RGBA8 right C=2 image")
    args = parser.parse_args()
    views = {name: scene_views(name) for name in SCENES}
    results = dict(simulated=fixed_views(views), right=discriminating_pair(views))
    reordered(views)
    expansion()
    sparse_dispatch()
    limits()
    encoding()
    if args.runs:
        results["direct"] = originals(args.runs, views)
    if args.right_cut:
        _, _, mask, rays = views["right"]
        image = args.right_cut.read_bytes()
        wanted = expected_hits(rays, {(1, 0), (1, 1)})
        compare_pixels(image, wanted, mask)
        results["rightCut"] = hashlib.sha256(image).hexdigest()
    print(json.dumps(dict(results, rejected=REJECTED), indent=2))
