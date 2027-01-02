"""Independent ballistic, binding and original-order consumption checks."""

import math
from collections import defaultdict
from types import SimpleNamespace

from check_pressure import (EMPTY_CHECK, EMPTY_ITEM, INDICES, array, bits, check, execution,
                            expect, floats, positions, uint)
from frustum_reference import KEEP, OUT, eight, point

FACES = 6
SECTION = 4
VERTICES = positions(1.)
SQUARE = [1., 0, 0, 0, 0, 1., 0, 0, 0, 0, 0, -1., 0, 0, 1., 0]


def recipe(rain):
    moving = 32 if rain else 1
    objects = {1: (1, -1., 2., False)}
    targets = []
    for wave in range(2 if rain else 1):
        start = wave * 35
        targets.extend([start+1, start+25, start+35])
        for i in range(moving):
            objects[len(objects)+1] = start+1, 1+i/moving, 2-.25*(i % 5), True
    targets.append(targets[-1]+1)
    objects[len(objects)+1] = targets[-1], 1., 2., False
    return objects, targets, moving+1


def center(body, tick):
    birth, x, y, moving = body
    t = (tick-birth)/60 if moving else 0
    return x+12*t, y-9.81*t*t/2, -4.


def transform(body, tick):
    return bits(1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, *center(body, tick), 1)


def trace(source, steps, rain):
    objects, targets, slots = recipe(rain)
    header, *events = source.splitlines()
    expect(header, f"foundry-cpu-1 60 {slots} 0 {slots} {targets[-1]} {2*len(objects)}", "recipe")
    expect(len(events), 2*len(objects), "event count")
    for obj, (birth, x, y, moving) in objects.items():
        config, burst = events[2*obj-2:2*obj]
        prefix = f"{birth} {2*obj-1} 0 configure-aligned cube 0 0 1 0.5 "
        check(config.startswith(prefix), f"object {obj} alignment")
        expect(list(map(float, config[len(prefix):].split())),
               [9.81 if moving else 0., x, y, -4., 12. if moving else 0., 0., 0., 0., 0., 0.],
               f"object {obj} launch")
        expect(burst, f"{birth} {2*obj} 0 burst 1", f"object {obj} burst")
    lines = defaultdict(list)
    previous = 0
    for line in steps.splitlines():
        tag, t, *rest = line.split()
        tick = int(t)
        check(tag == "tick" and previous <= tick <= targets[-1], "tick order")
        previous = tick
        lines[tick].append(rest)
    live, deaths = {}, {}
    for tick in range(targets[-1]+1):
        born = [obj for obj, body in objects.items() if body[0] == tick]
        for obj, body in list(live.items()):
            if center(body, tick)[1] <= .5:
                deaths[obj] = tick
                del live[obj]
        live.update({obj: objects[obj] for obj in born})
        count = len(live)+len(deaths)
        at = f"T{tick}"
        entries = iter(lines[tick])
        expect(next(entries), ["event", str(count*2)], at+" serial")
        if count:
            expect(next(entries), f"emitter 0 config {count*2-1} emissions {count} rate 0 remainder 0".split(),
                   at+" emitter")
        for obj in sorted(k for k, t in deaths.items() if t == tick):
            death = next(entries)
            expect(death[:4], ["death", str(obj), "contact", "position"], at+" death")
            check(math.dist(list(map(float, death[4:])), center(objects[obj], tick)) < 1e-10,
                  at+" contact")
        for obj in born:
            expect(next(entries), f"candidate 0/{obj}/0 config {2*obj-1} birth {obj}".split(), at+" birth")
        expect(next(entries), f"live {len(live)} births {count} deaths {len(deaths)} rejected 0".split(),
               at+" membership")
        for obj, body in live.items():
            entry = next(entries)
            expected = (f"object {obj} key 0/{obj}/0 born {body[0]} config {2*obj-1} shape cube "
                        f"material 0 size 1 radius 0.5 velocity {12 if body[3] else 0} 0 0 spin").split()
            expect(entry[:len(expected)], expected, at+" object")
            spin, label, x, y, z, rotation, *q = entry[len(expected):]
            check(float(spin) == 0 and label == "position" and rotation == "rotation" and
                  list(map(float, q)) == [1, 0, 0, 0] and
                  math.dist([float(x), float(y), float(z)], center(body, tick)) < 1e-10,
                  at+" pose")
        check(next(entries, None) is None, at+" extra event")
    expect(deaths[2], 35, "B lifetime")
    return objects, deaths


def inputs(view, objects, deaths, generations, active, n, observed, followed, runs):
    study, tick = view["study"], view["tick"]
    at = f"view {n}"
    expected = {k: v for k, v in objects.items() if v[0] <= tick < deaths.get(k, math.inf)}
    expect(view["live"], len(expected), at+" live")
    expect(view["draws"], FACES*len(expected), at+" direct path")
    expect(study["live"], len(expected), at+" population")
    expect(study["tick"], tick, at+" tick")
    edits = []
    for obj, row in list(active.items()):
        if obj not in expected:
            edits.append(["remove", obj, *row["instance"]])
            del active[obj]
    # Simultaneous deaths are processed by ID, replacing the erased dense
    # element with the tail. Updates retain that order, unlike sorted births.
    order = []
    for step in range(1, tick+1):
        for obj in sorted(k for k, death in deaths.items() if death == step):
            order[order.index(obj)] = order[-1]
            order.pop()
        order.extend(k for k, body in objects.items() if body[0] == step)
    edits.extend(["update", obj] for obj in order if obj in active and objects[obj][3])
    proof = array(study["objects"], at+" objects")
    expect([row["id"] for row in proof], list(expected), at+" object IDs")
    occupied = {row["instance"][0] for row in active.values()}
    for row in proof:
        obj = row["id"]
        body = expected[obj]
        slot, generation = row["instance"]
        if obj not in active:
            check(uint(slot, at+" slot") < len(generations) and slot not in occupied,
                  at+" occupied slot")
            occupied.add(slot)
            generations[slot] += 1
            expect(generation, generations[slot], at+" reuse generation")
            edits.append(["create", obj, slot, generation, 0, 1, 0, 1])
            # These waves start only after the preceding wave has fully retired.
            # Later deaths leave holes in this order, never slide a survivor's maps.
            runs[obj] = len(active) * FACES
            active[obj] = row
        old = active[obj]
        expect(row, dict(id=obj, birth=body[0], candidate=[0, obj, 0], first=old["first"],
                         instance=old["instance"], geometry=[0, 1], transform=transform(body, tick)),
               at+" binding")
        check(old["first"] == n if body[0] == tick else old["first"] < n, at+" binding interval")
        active[obj] = row
    expect(view["edits"], edits, at+" edits")
    if followed is None:
        # The historical recorder sampled a population ordinal. Do not relabel
        # its frozen section as the subsequent owner of B's slot.
        focus = proof[1 if len(proof) > 1 else 0]
        check("slotOwner" not in study, at+" legacy slot")
    else:
        owner = next((r for r in proof if r["instance"][0] == followed), None)
        expect(study["slotOwner"], dict(object=owner["id"], instance=owner["instance"])
               if owner else None, at+" slot owner")
        focus = owner if owner else active[1]
    expect(study["object"], focus["id"], at+" object")
    if observed:
        override = focus["id"] == 2
        material = [int(override), 1]
        expect(study["binding"], dict(sequence=n, revision=view["revision"], instance=focus["instance"],
               section=SECTION, geometry=[0, 1], material=material, default=[0, 1],
               override=material if override else None, map=runs[focus["id"]]+SECTION,
               range=[8, 2], indices=[16, 17, 18], vertex=VERTICES[16], matrix=focus["transform"],
               color=bits(int(not override), int(override), 0, 1)), at+" frozen section")
    return {r["instance"][0]: r for r in proof}


def original(result, by_slot, maps, capacity, n, selected):
    """Validate the actual prefix before any cross-Run comparison."""
    at = f"view {n}"
    clip = floats(result["clip"])
    check(len(clip) == 16 and math.dist(clip, SQUARE) < 1e-5, at+" camera")
    visible, refs = {}, {}
    fixed = [EMPTY_ITEM]*maps
    for slot, body in by_slot.items():
        ref = eight([-.5]*3, [.5]*3, floats(body["transform"]), clip)
        check(ref["decision"] in (KEEP, OUT), at+" unclear decision")
        refs[body["id"]] = ref
        if ref["decision"] == KEEP:
            visible[slot] = body
            # The map interval follows creation order, not the recycled instance slot.
            first = (list(by_slot).index(slot))*FACES
            for face in range(FACES):
                fixed[first+face] = [slot, face, body["instance"][1], 1]
    requested = len(visible)*FACES
    effective = min(capacity, requested)
    stats = dict(sequence=n, tested=len(by_slot), passed=len(visible), requested=requested,
                 effective=effective, dropped=requested-effective, overflow=int(requested > capacity),
                 invalidInputs=0, numericFallbacks=0, invalidWorkItems=0)
    expect(result["statistics"], stats, at+" statistics")
    expect(result["fixed"], fixed, at+" fixed")
    items, checks = array(result["list"], at+" list"), array(result["checks"], at+" checks")
    expect([len(items), len(checks)], [capacity, capacity], at+" capacities")
    expect(items[effective:], [EMPTY_ITEM]*(capacity-effective), at+" list tail")
    expect(checks[effective:], [EMPTY_CHECK]*(capacity-effective), at+" check tail")
    seen, owners, position = set(), [], None
    for i, item in enumerate(items[:effective]):
        slot, face, generation, geometry = item
        name = f"{at} list[{i}]"
        if i % FACES == 0:
            check(slot in visible and slot not in seen, name+" membership")
            block = slot
            seen.add(slot)
        body = visible[block]
        expect(item, [block, i % FACES, body["instance"][1], 1], name+" continuity")
        obj = body["id"]
        owners.append(obj)
        if obj == selected and face == SECTION:
            position = i
        indices = INDICES[6*face:6*face+3]
        local = VERTICES[indices[0]] + bits(1)
        matrix = floats(body["transform"])
        words = checks[i]["world"]
        expect(checks[i], dict(status=1, instance=[slot, generation], geometry=[0, geometry],
               section=face, map=list(by_slot).index(slot)*FACES+face,
               material=[int(obj == 2 and face == SECTION), 1], range=[2*face, 2],
               indices=indices, local=local, world=words), name+" consumer")
        check(len(words) == 4 and all(uint(word, name) >= 0 for word in words)
              and math.dist(point(matrix, floats(local)), floats(words)) < 1e-5, name+" transform")
    return dict(statistics=stats, original=items[:effective], owners=owners, selected=position,
                references=refs, consumed=effective)


def dispatches(view, maps, capacity, busy):
    execution(dict(view, execution=view["study"]["execution"]), True, capacity, busy,
              SimpleNamespace(maps=maps, tested=view["live"]), updates=view["tables"],
              geometry_bytes=8*1024*1024)
