"""CPU oracle for compact sections, expanded mesh groups and two-cube visibility."""

import math
from pathlib import Path
import sys
from typing import NamedTuple

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))
from check_offscreen import BLUE, GREEN, RED, bits, check
from check_pressure import EMPTY_ITEM, FACES, INDICES, blocks, expect, floats, positions, transform, uint
from frustum_reference import BAND, KEEP, eight, point


SIZE = 64
GROUP_TRIANGLES = 16
ROW = 32768
MAX_GROUPS = 1 << 22
THREADS = 64
MAX_DISPATCH = 65535
LOCAL_BITS = 7
BACKGROUND = 0xffffffff


# Model the proposed single bucket, 16 triangles per group and one record.
# A count of zero still records (0, 1, 1) if the view has candidates and storage.
def grid(count):
    check(uint(count, "groups") <= MAX_GROUPS, "mesh record limit")
    return [min(count, ROW), max(1, (count + ROW-1)//ROW), 1]


def check_dispatch(entries, compute_x, operation):
    groups = (entries + THREADS-1)//THREADS
    limit = min(MAX_DISPATCH, uint(compute_x, "compute X"))
    check(groups <= limit, f"{operation} dispatch needs {groups} groups, limit {limit}")


def preflight(capacity, maps, sections, upper, budget, *, instances, limited=False,
              compute_x=MAX_DISPATCH, axes=(MAX_DISPATCH, MAX_DISPATCH, MAX_DISPATCH),
              total=MAX_GROUPS, view_bytes=0xffffffff):
    """Check the slot scan, linear clears and worst padded mesh dispatch without allocating."""
    check(uint(capacity, "capacity") <= uint(maps, "maps"), "capacity exceeds maps")
    check(uint(sections, "sections") <= maps, "sections exceed maps")
    check(limited or capacity >= sections, "incomplete product request")
    check(uint(upper, "upper") >= sections and bool(upper) == bool(sections), "group bound")
    # One four-word item is reserved even when the list has no logical slots.
    check(max(1, capacity)*16 <= view_bytes, "list byte range")
    if not sections:
        return False
    # Append scans the entire slot range even when every reservation will overflow.
    check(uint(instances, "instance slots") > 0, "no slots for candidates")
    check_dispatch(instances, compute_x, "instance")
    if not capacity:
        return False
    check(uint(budget, "budget") >= upper, "group budget")
    maximum = grid(upper)
    check(upper*16 <= view_bytes, "group byte range")
    check(len(axes) == 3 and all(n <= limit for n, limit in zip(maximum, axes)), "mesh axis")
    check(math.prod(maximum) <= total, "padded mesh grid")
    check_dispatch(max(capacity, upper), compute_x, "clear")
    return True


def group_count(triangles):
    check(uint(triangles, "triangles") > 0, "empty section")
    return (triangles + GROUP_TRIANGLES-1)//GROUP_TRIANGLES


def verify_groups(lengths, table, count, upper):
    """One contiguous run per retained item. Different items may expand in any order."""
    expect(count, sum(group_count(n) for n in lengths), "group count")
    check(count <= upper and len(table) == upper, "group storage")
    seen = set()
    cursor = 0
    while cursor < count:
        check(type(table[cursor]) is list and len(table[cursor]) == 4, "group fields")
        index = uint(table[cursor][0], "group owner")
        check(index < len(lengths) and index not in seen, "group owner")
        seen.add(index)
        for offset in range(0, lengths[index], GROUP_TRIANGLES):
            size = min(lengths[index]-offset, GROUP_TRIANGLES)
            expect(table[cursor], [index, offset, size, 0], f"group[{cursor}]")
            cursor += 1
    check(len(seen) == len(lengths), "missing expansion")
    expect(table[count:], [EMPTY_ITEM]*(upper-count), "group tail")


def verify_work(sizes, passing, capacity, work, *, maps, budget, limited=False, compute_x=MAX_DISPATCH):
    """sizes lists triangle counts by instance slot and local section. Disabled slots are empty."""
    upper = sum(group_count(n) for sections in sizes for n in sections)
    candidates = sum(map(len, sizes))
    draw = preflight(capacity, maps, candidates, upper, budget, instances=len(sizes),
                     limited=limited, compute_x=compute_x)
    lengths = tuple(len(row) if slot in passing else 0 for slot, row in enumerate(sizes))
    demand = sum(lengths)
    effective = min(capacity, demand)
    expect(work["bucket"], [demand, effective, demand-effective, int(demand > capacity)], "bucket")
    items = work["items"]
    prefix = items[:effective]
    check(all(type(item) is list and len(item) == 4 for item in prefix), "item fields")
    blocks(prefix, effective, lengths)
    expect(items[effective:], [EMPTY_ITEM]*(capacity-effective), "list tail")
    retained = [sizes[slot][face] for slot, face, _, _ in prefix]
    verify_groups(retained, work["groups"], work["count"], upper if draw else 0)
    expect(work["commands"], [grid(work["count"])] if draw else [], "commands")
    return prefix


def encode(group, local):
    uint(group, "group field", 32-LOCAL_BITS)
    check(uint(local, "local") < GROUP_TRIANGLES, "local field")
    return ((group << LOCAL_BITS) | local).to_bytes(4, "little")


def decode(rgba, count, table):
    """Decode after verifying the table and its relationship to the prefix."""
    check(type(rgba) is bytes and len(rgba) == 4, "RGBA8 width")
    code = int.from_bytes(rgba, "little")
    if code == BACKGROUND:
        return None
    group, local = divmod(code, 1 << LOCAL_BITS)
    check(group < count, "group outside valid prefix")
    index, offset, size, _ = table[group]
    check(local < size, "triangle outside group")
    return index, offset+local


class Surface(NamedTuple):
    slot: int
    section: int
    triangle: int
    mapping: int
    material: int


class Triangle(NamedTuple):
    surface: Surface
    corners: tuple


def color(hit):
    return BLUE if hit is None else (RED, GREEN)[hit.material]


def geometry(case, replay=None):
    """Construct the first publication from the recipe or a checked FP32 input record."""
    clip = bits(1,0,0,0, 0,1,0,0, 0,0,0,-1, 0,-.26,.1,2)
    if replay is not None:
        clip = replay["publications"][0]["worldToClip"]
    clip = floats(clip)
    passing, triangles = [], {}
    for slot in range(len(case.origins)):
        if replay is None:
            world = transform(slot, case)
            low, high = (bits(*([end]*3)) for end in (-.5, .5))
            vertices, indices = positions(1), INDICES
            sections = [[2*i, 2, [0, 0, 1]] for i in range(FACES)]
            override = [0, 1, 1] if slot == 1 else None
        else:
            edit = replay["edits"][slot]
            mesh = replay["meshes"][edit["geometry"][1]]
            world, override = edit["transform"], edit["override"]
            low, high = mesh["box"]
            vertices, indices, sections = mesh["positions"], mesh["indices"], mesh["sections"]
        world = floats(world)
        decision = eight(floats(low), floats(high), world, clip)["decision"]
        check(decision != BAND, "ambiguous reference cube")
        if decision == KEEP:
            passing.append(slot)
        corners = []
        for vertex in vertices:
            x, y, z, w = point(clip, point(world, (*floats(vertex), 1)))
            # Near clipping is unnecessary here. Side clipping is implicit in the viewport.
            check(0 < z <= w, "unsupported reference depth")
            corners.append((x, y, w))
        for face, (first, length, default) in enumerate(sections):
            material = override if override and face == 1 else default
            for n in range(first, first+length):
                verts = tuple(corners[i] for i in indices[3*n:3*n+3])
                surface = Surface(slot, face, n, slot*FACES+face, material[1])
                triangles[slot, face, n-first] = Triangle(surface, verts)
    check(tuple(passing) == case.passing_slots, "five-plane membership")
    return triangles, passing


def project(corner):
    x, y, distance = corner
    return SIZE/2 * (1+x/distance), SIZE/2 * (1-y/distance)


def stable_mask(triangles, direct=None):
    """Exclude a common band around every projected source edge before choosing a prefix."""
    band = 1/16
    stable = set(range(SIZE*SIZE))
    for triangle in triangles:
        p = list(map(project, triangle.corners))
        # In this cube topology the internal diagonal joins corners 0 and 2.
        # For the Direct baseline only the winning face's diagonal matters.
        for edge, ((x, y), (u, v)) in enumerate(zip(p, p[1:]+p[:1])):
            diagonal = edge == (2 if triangle.surface.triangle % 2 == 0 else 0)
            dx, dy = u-x, v-y
            length2 = dx*dx + dy*dy
            for row in range(max(0, int(min(y, v)-band)), min(SIZE, int(max(y, v)+band)+1)):
                for col in range(max(0, int(min(x, u)-band)), min(SIZE, int(max(x, u)+band)+1)):
                    a, b = col+.5-x, row+.5-y
                    t = max(0, min(1, (a*dx+b*dy)/length2)) if length2 else 0
                    if (a-t*dx)**2 + (b-t*dy)**2 < band**2:
                        index = row*SIZE+col
                        if direct is not None and diagonal:
                            hit = direct[index]
                            if hit is None or hit[:2] != triangle.surface[:2]:
                                continue
                        stable.discard(index)
    return stable


def cross(a, b):
    return (a[1]*b[2]-a[2]*b[1], a[2]*b[0]-a[0]*b[2], a[0]*b[1]-a[1]*b[0])


def dot(a, b):
    return a[0]*b[0]+a[1]*b[1]+a[2]*b[2]


def intersections(triangles):
    """Two-sided ray intersections, independent of screen rasterization and all generated IDs."""
    hits = [[] for _ in range(SIZE*SIZE)]
    for triangle in triangles:
        a, b, c = triangle.corners
        edge = tuple(y-x for x, y in zip(a, b))
        other = tuple(y-x for x, y in zip(a, c))
        origin = tuple(-v for v in a)
        q = cross(origin, edge)
        for index, ray_hits in enumerate(hits):
            y, x = divmod(index, SIZE)
            ray = ((2*x+1)/SIZE-1, 1-(2*y+1)/SIZE, 1)
            p = cross(ray, other)
            det = dot(edge, p)
            if det:
                u, v = dot(origin, p)/det, dot(ray, q)/det
                if 0 <= u and 0 <= v and u+v <= 1:
                    distance = dot(other, q)/det
                    if distance > 0:
                        ray_hits.append((distance, triangle.surface))
    return [sorted(row) for row in hits]


def expected_hits(intercepts, retained=None):
    """Use all enabled sections for Direct. Pass a frozen subset for a limited experiment."""
    return [next((hit for _, hit in row if retained is None or hit[:2] in retained), None)
            for row in intercepts]


def compare_pixels(image, expected, stable):
    check(len(image) == SIZE*SIZE*4, "image size")
    # Report the discriminating pixel first even if scan order finds another difference earlier.
    center = 32*SIZE+40
    order = [center] if center in stable else []
    for index in order + sorted(stable-{center}):
        want = color(expected[index])
        got = image[4*index:4*index+4]
        check(got == want, f"pixel {index%SIZE},{index//SIZE} expected {want.hex()} got {got.hex()}")


def compare_visibility(buffer, work, expected, stable):
    check(len(buffer) == SIZE*SIZE*4, "visibility size")
    for index, want in enumerate(expected):
        decoded = decode(buffer[4*index:4*index+4], work["count"], work["groups"])
        actual = None
        if decoded is not None:
            item, local = decoded
            slot, section, _, _ = work["items"][item]
            # The fixed cube uses two triangles per face. Recover the standard
            # address independently of the mesh sections used by the ray oracle.
            actual = Surface(slot, section, 2*section+local, FACES*slot+section,
                             int(slot == 1 and section == 1))
        if index in stable:
            check(actual == want, f"identity {index%SIZE},{index//SIZE} expected {want} got {actual}")
