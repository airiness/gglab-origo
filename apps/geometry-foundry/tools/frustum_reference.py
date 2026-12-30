"""Homogeneous eight-corner reference and bounded append membership search."""

from itertools import combinations, product
import math

from check_pressure import EMPTY_CHECK, EMPTY_ITEM, array, bits, blocks, check, expect, floats, uint


PLANES = ("left", "right", "bottom", "top", "near")
LENGTHS = (6, 2, 6)
MAPS = sum(LENGTHS)
KEEP, OUT, BAND = "retain", "reject", "band"


def point(matrix, v):
    return [math.fsum(matrix[r+4*c]*v[c] for c in range(4)) for r in range(4)]


def eight(low, high, world, clip):
    """Column-major affine object, infinite reverse-Z lens. No division by w."""
    values = []
    for xyz in product(*zip(low, high)):
        x, y, z, w = point(clip, point(world, (*xyz, 1)))
        values.append((w+x, w-x, w+y, w-y, w-z))
    maxima = list(map(max, zip(*values)))
    local = [max(abs(a), abs(b)) for a, b in zip(low, high)] + [1]
    scales = point(list(map(abs, world)), local)
    margins = [32 * 2**-24 * math.fsum(scales[c] * (abs(clip[4*c+3])+abs(clip[4*c+r]))
               for c in range(4)) for r in (0, 0, 1, 1, 2)]
    check(all(map(math.isfinite, maxima+margins)), "unusable corner input")
    reject = [name for name, m, e in zip(PLANES, maxima, margins) if m < -2*e]
    return dict(maxima=maxima, margin=margins, outside=reject,
                anyCorner=any(min(p) >= 0 for p in values),
                decision=OUT if reject else KEEP if min(maxima) >= 0 else BAND)


def compatible(lengths, decisions, prefix, passed, requested, complete, limit=4096, *, fallbacks=0):
    """Count legal sets, never assignments to hidden list indices. None means unresolved."""
    check(len(lengths) == len(decisions), "lengths")
    mandatory = {i for i, state in enumerate(decisions) if state == KEEP}
    observed = {item[0] for item in prefix}
    check(0 <= fallbacks <= passed, "fallbacks exceed passed")
    check(all(decisions[i] in (KEEP, BAND, OUT) for i in observed), "disabled append member")
    required = mandatory | observed
    if complete:
        check(observed == required and len(prefix) == requested, "incomplete full membership")
    # Each selected outside instance needs its own fallback, including a partial
    # final block. Any remaining fallbacks can belong to other passing instances.
    remaining = fallbacks - sum(decisions[i] == OUT for i in required)
    check(remaining >= 0, "outside append prefix exceeds fallback count")
    optional = [i for i, state in enumerate(decisions) if i not in required and
                (state == BAND or (state == OUT and remaining > 0))]
    count, demand = passed-len(required), requested-sum(lengths[i] for i in required)
    check(0 <= count <= len(optional) and (not complete or count == 0), "passed incompatible")
    check(count <= sum(decisions[i] == BAND for i in optional) + remaining,
          "passed requires more outside fallbacks")
    candidates = sorted(lengths[i] for i in optional)
    check(sum(candidates[:count]) <= demand <= sum(candidates[len(candidates)-count:]),
          "requested outside bounds")
    if count == 0:
        return 1
    answers = 0
    for index, selection in enumerate(combinations(optional, count)):
        if index >= limit:
            return None
        if sum(decisions[i] == OUT for i in selection) <= remaining:
            answers += sum(lengths[i] for i in selection) == demand
    check(answers > 0, f"incompatible passed/requested ({passed}, {requested})")
    return answers


def read_sections(result, bodies, lengths, enabled, references, cull, capacity, detailed, n):
    stats = result["statistics"]
    passed = uint(stats["passed"], "passed")
    requested = uint(stats["requested"], "requested")
    fallbacks = uint(stats["numericFallbacks"], "fallback count")
    effective = min(capacity, requested)
    check(fallbacks <= passed <= sum(enabled) and (cull or not fallbacks), "fallbacks or passed")
    expect(stats, dict(sequence=n, tested=sum(enabled), passed=passed, requested=requested,
           effective=effective, dropped=requested-effective, overflow=int(requested > effective),
           invalidInputs=0, invalidWorkItems=0, numericFallbacks=fallbacks), "statistics")
    # A fallback counter belongs to append only. It does not identify a fixed decision.
    decisions = [(ref["decision"] if cull else KEEP) if on else None
                 for on, ref in zip(enabled, references)]
    report = dict(sequence=n, fallbackCount=fallbacks, fixed=None, prefix=None,
                  requested=requested, passed=passed, effective=effective)
    if 0 < fallbacks < sum(enabled):
        report["unresolved"] = "aggregate fallback"
    prefix = []
    if detailed:
        fixed = array(result["fixed"], "fixed")
        check(len(fixed) == sum(lengths), "fixed size")
        fixed_set = []
        start = 0
        for slot, length in enumerate(lengths):
            entries = fixed[start:start+length]
            present = any(v != EMPTY_ITEM for v in entries)
            expect(entries, [[slot, j, 1, 1] for j in range(length)] if present else
                   [EMPTY_ITEM]*length, f"fixed[{start}]")
            check(not present or enabled[slot], "disabled fixed member")
            if present:
                fixed_set.append(slot)
            if enabled[slot]:
                state = decisions[slot]
                ref = references[slot]
                nearest = PLANES[min(range(5), key=lambda j: ref["maxima"][j])]
                check(state == BAND or present == (state == KEEP),
                      f"fixed slot {slot} expected {state} planes {ref['outside']} minimum {nearest}")
            start += length
        report["fixed"] = fixed_set
        items = array(result["list"], "list")
        checks = array(result["checks"], "checks")
        check(len(items) == len(checks) == capacity, "Work capacity")
        prefix = items[:effective]
        blocks(prefix, effective, lengths)
        expect(items[effective:], [EMPTY_ITEM]*(capacity-effective), "list tail")
        expect(checks[effective:], [EMPTY_CHECK]*(capacity-effective), "checks tail")
        for index, item in enumerate(prefix):
            slot, section = item[:2]
            body = bodies[slot]
            check(enabled[slot], f"disabled append member at {index}")
            value = checks[index]
            name = f"checks[{index}]"
            first, count, indices, local = body["sections"][section]
            words = array(value["world"], name+" world")
            check(len(words) == 4 and all(uint(v, name) >= 0 for v in words), name+" world")
            expect(value, dict(instance=[slot, 1], geometry=body["geometry"], section=section,
                   map=sum(lengths[:slot])+section, material=[0, 1], range=[first, count],
                   indices=indices, status=1, local=bits(*local, 1), world=words), name)
            matrix = floats(body["matrix"])
            expected = point(matrix, (*local, 1))
            # Bound the consumer's FP32 multiply-adds by the absolute terms of this
            # dot product. Avoid a metre-scale relative tolerance at large offsets.
            scales = point(list(map(abs, matrix)), [*map(abs, local), 1])
            world = floats(words)
            for axis in range(3):
                terms = [matrix[c*4+axis]*local[c] for c in range(3)]
                if sum(t != 0 for t in terms) <= 1:
                    check(world[axis] == floats(bits(expected[axis]))[0], name+" world")
                else:
                    check(abs(expected[axis]-world[axis]) <= 4*2**-24*scales[axis], name+" world")
            check(world[3] == 1, name+" world w")
        report["prefix"] = [item[:2] for item in prefix]
    else:
        check(not {"fixed", "list", "checks"}.intersection(result), "statistics payload")
    report["solutions"] = compatible(lengths, decisions, prefix, passed, requested,
                                     detailed and effective == requested, fallbacks=fallbacks)
    if report["solutions"] is None:
        report["unresolved"] = "search budget"
    return report
