"""Independent paper examples. No device, window or recorded winner required."""

from itertools import product
import math
from pathlib import Path
import random
import sys

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))
from check_pressure import EMPTY_ITEM, bits, expect, floats
from compare_storm import check_targets
from frustum_reference import BAND, KEEP, OUT, compatible, eight, read_sections
from frustum_window import summary, verify_schedule as spatial_plan
from pressure_window import verify_schedule as pressure_plan


def reject(reason, call):
    try:
        call()
    except ValueError as exc:
        if reason not in str(exc):
            raise
        print("Rejected", str(exc))
        return
    raise AssertionError("Expected rejection: "+reason)


CLIP = [1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 0, -1, 0, 0, 1, 0]


def box(x, y=0, z=-4, width=1):
    return [width, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, x, y, z, 1]


def measure(matrix):
    return eight([-1]*3, [1]*3, matrix, CLIP)


def fallback_cases():
    inside, band, outside = (measure(box(x)) for x in (3, 6.00001, 9))
    assert inside["maxima"] == [9, 3, 6, 6, 4]

    def sample(refs, passed, demand, fallbacks, fixed=None):
        # Zero capacity keeps the fixed result observable without a compact list.
        stats = dict(sequence=1, tested=len(refs), passed=passed, requested=demand,
                     effective=0, dropped=demand, overflow=int(demand > 0), invalidInputs=0,
                     invalidWorkItems=0, numericFallbacks=fallbacks)
        result = dict(statistics=stats)
        if fixed is not None:
            result.update(fixed=fixed, list=[], checks=[])
        return read_sections(result, [], (6, 2, 6)[:len(refs)], [True]*len(refs), refs,
                             True, 0, fixed is not None, 1)

    full = [[0, i, 1, 1] for i in range(6)]
    empty = [EMPTY_ITEM]*6
    reject("fixed slot 0 expected retain", lambda: sample([inside], 1, 6, 1, empty))
    reject("fixed slot 0 expected reject", lambda: sample([outside], 1, 6, 1, full))
    for fixed in (empty, full):
        assert sample([band], 1, 6, 1, fixed)["solutions"] == 1
    assert sample([inside], 1, 6, 1, full)["fixed"] == [0]
    assert sample([outside], 1, 6, 1)["solutions"] == 1
    reject("fallbacks or passed", lambda: sample([outside], 0, 0, 1))
    reject("passed", lambda: sample([outside], 1, 6, 0))
    reject("bounds", lambda: sample([outside], 1, 2, 1))
    reject("bounds", lambda: sample([inside, band, band], 1, 2, 1))
    reject("fallback", lambda: sample([outside]*3, 2, 12, 1))
    assert sample([outside]*3, 2, 12, 2)["solutions"] == 1
    assert sample([outside]*3, 1, 6, 1)["solutions"] == 2
    # The total of twelve is possible only with both outside bodies.
    reject("incompatible", lambda: sample([outside, band, outside], 2, 12, 1))
    assert sample([outside, band, outside], 2, 8, 1)["solutions"] == 2
    refs = [inside, band, band]
    reject("fixed slot 0 expected retain", lambda: sample(refs, 1, 6, 1, [EMPTY_ITEM]*14))
    report = sample(refs, 1, 6, 1, full+[EMPTY_ITEM]*8)
    assert report["solutions"] == 1 and report["unresolved"] == "aggregate fallback"
    report.update(plan=dict(cull=True), enabled=[True]*3, encoded=refs)
    counts = summary(dict(views=[dict(report=report)]))
    assert counts["fixed clear"] == counts["append fallbacks"] == 1 and counts["band"] == 2

    lengths = (6, 2, 6)
    states = (OUT, BAND, OUT)
    partial = full[:1]
    assert compatible(lengths, states, partial, 2, 8, False, fallbacks=1) == 1
    reject("prefix", lambda: compatible(lengths, states, partial, 1, 6, False))
    reject("bounds", lambda: compatible(lengths, states, partial, 2, 12, False, fallbacks=1))
    assert compatible(lengths, states, full, 1, 6, True, fallbacks=1) == 1
    reject("full membership", lambda: compatible(lengths, (OUT, KEEP, OUT), full,
                                                 1, 6, True, fallbacks=1))
    # Three pairs, two valid answers. An incomplete search cannot count them.
    for demand in (8, 12):
        assert compatible(lengths, states, [], 2, demand, False, limit=2, fallbacks=1) is None
    assert compatible(lengths, states, [], 2, 8, False, limit=3, fallbacks=1) == 2
    reject("incompatible", lambda: compatible(lengths, states, [], 2, 12, False,
                                              limit=3, fallbacks=1))


def schedule_cases():
    views = [dict(pressure=dict(plan={}), frustum=dict(plan={}))]
    meta = dict(pressure=dict(budget=1824))
    plans = dict(pressure=dict(version=1, budget=1824, frames=[{}]),
                 frustum=dict(version=1, frames=[{}]))
    for name, verify in (("pressure", pressure_plan), ("frustum", spatial_plan)):
        clean = {name: plans[name]}
        verify(meta, views, clean)
        reject("mixed experiments", lambda: verify(meta, views, plans))
        verify(meta, views, clean)


def core():
    for x, decision in ((3, KEEP), (4.5, KEEP), (5.5, KEEP), (6, KEEP),
                        (6.00001, BAND), (6.5, OUT)):
        sample = measure(box(x))
        expect(sample["decision"], decision, "right plane")
        assert sample["maxima"][1] == 6-x and sample["margin"][1] == (6+x)*2**-19
    board = measure(box(0, width=8))
    assert board["decision"] == KEEP and not board["anyCorner"]
    assert measure(box(0, z=-1000000))["decision"] == KEEP
    for m, face in zip((box(-7), box(7), box(0, -7), box(0, 7), box(0, z=.5)),
                       ("left", "right", "bottom", "top", "near")):
        expect(measure(m)["outside"], [face], "outside face")
    prefix = [[0, i, 1, 1] for i in range(6)]
    states = (KEEP, BAND, BAND)
    # Rotate complete sets into one common six-entry prefix. Only the two
    # aggregate fields (and their arithmetic consequences) distinguish them.
    for m, legal in ((14, {(1, 6): 1, (2, 8): 1, (2, 12): 1, (3, 14): 1}),
                     (18, {(1, 6): 1, (2, 12): 2, (3, 18): 1})):
        lengths = (6, m-12, 6)
        for key, answers in legal.items():
            assert compatible(lengths, states, prefix, *key, False) == answers
        reject("incompatible" if m == 14 else "bounds",
               lambda: compatible(lengths, states, prefix, 2, 10, False))
    # A partial X still adds two requests. Y cannot be inserted mid-block.
    assert compatible((6, 2, 6), states, prefix+[[1, 0, 1, 1]], 2, 8, False) == 1
    reject("bounds", lambda: compatible((6, 2, 6), states, prefix+[[1, 0, 1, 1]], 2, 7, False))
    assert compatible((6, 2, 6), states, prefix, 2, 10, False, limit=1) is None
    assert compatible((6, 6, 6), states, prefix, 2, 12, False, limit=1) is None
    fallback_cases()
    schedule_cases()
    views = [dict(tick=1, extent=[1024, 640])]
    schedule = dict(ticks=[1], extents=[[1024, 640]])
    check_targets(schedule, views, "plan")
    for key, value in (("ticks", [True]), ("ticks", [1.]), ("extents", [[1024., 640]]),
                       ("extents", [[1024, True]]), ("extents", [[640, 1024]])):
        reject("schedule "+key, lambda: check_targets(dict(schedule, **{key: value}), views, "plan"))
    check_targets(schedule, views, "restored")


def extended():
    rng = random.Random(1729)
    # Independently evaluate the five affine inequalities at the centre, then
    # add the extent of a centred unit box along each signed axis.
    for _ in range(512):
        m = floats(bits(*(rng.uniform(-4, 4) if i % 4 != 3 else int(i == 15)
                          for i in range(16))))
        actual = measure(m)
        expected = []
        for axis, sign in ((0, 1), (0, -1), (1, 1), (1, -1), (2, -1)):
            def component(c):
                return -m[c+2] + (sign*m[c+axis] if axis != 2 else -m[c+3])
            expected.append(component(12)+sum(abs(component(i)) for i in (0, 4, 8)))
        assert all(math.isclose(x, y, abs_tol=1e-12) for x, y in zip(actual["maxima"], expected))
    for lengths in product((2, 3, 6), repeat=3):
        for first in range(3):
            prefix = [[first, 0, 1, 1]]
            answers = {}
            for flags in product((False, True), repeat=3):
                if flags[first]:
                    key = sum(flags), sum(i for i, on in zip(lengths, flags) if on)
                    answers[key] = answers.get(key, 0)+1
            for passed in range(4):
                for demand in range(1, sum(lengths)+1):
                    try:
                        actual = compatible(lengths, [BAND]*3, prefix, passed, demand, False)
                    except ValueError:
                        actual = 0
                    assert actual == answers.get((passed, demand), 0)

    # Independent oracle: enumerate each body's possible execution outcomes.
    # Different fallback owners can explain the same passing set.
    drop, retain, fallback = range(3)
    outcomes = {KEEP: (retain, fallback), BAND: (drop, retain, fallback),
                OUT: (drop, fallback), None: (drop,)}
    for lengths in ((6, 2, 6), (6, 6, 6)):
        for states in product(outcomes, repeat=3):
            for prefix in ([], [[0, 0, 1, 1]]):
                possible = {}
                for events in product(*(outcomes[s] for s in states)):
                    if prefix and events[0] == drop:
                        continue
                    members = tuple(i for i, event in enumerate(events) if event != drop)
                    key = len(members), sum(lengths[i] for i in members), events.count(fallback)
                    possible.setdefault(key, set()).add(members)
                for key in product(range(4), range(sum(lengths)+1), range(4)):
                    passed, demand, count = key
                    try:
                        actual = compatible(lengths, states, prefix, passed, demand, False,
                                            fallbacks=count)
                    except ValueError:
                        actual = 0
                    assert actual == len(possible.get(key, ())), (lengths, states, prefix, key)


if __name__ == "__main__":
    if sys.argv[1] == "core":
        core()
    else:
        extended()
    print("Frustum", sys.argv[1], "passed")
