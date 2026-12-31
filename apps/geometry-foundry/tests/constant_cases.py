"""Independent tiny prefixes, capture grants and comparison controls. No device."""

from copy import deepcopy
from pathlib import Path
import sys
import unittest

ROOT = Path(__file__).resolve().parents[1]
sys.path[:0] = [str(ROOT/"tools"), str(ROOT.parents[1]/"tools"/"capture")]

import live
from constant_work import compare, stream
from check_pressure import bits
from study_reference import original
from study_access import registration, validate


def prefix(order):
    slots = {i: dict(id=i+1, instance=[i, 1],
                     transform=bits(1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 2*i-1, 2, -4, 1))
             for i in range(2)}
    fixed = [[i, face, 1, 1] for i in range(2) for face in range(6)]
    checks = []
    corners = ((1, -1, 1), (-1, -1, -1), (-1, 1, 1), (-1, -1, -1), (-1, -1, 1), (1, -1, -1))
    for i in order:
        slot, face = divmod(i, 6)
        vertex = 4*face
        x, y, z = [v/2 for v in corners[face]]
        checks.append(dict(instance=[slot, 1], geometry=[0, 1], section=face, map=i, status=1,
                           material=[int(i == 10), 1], range=[2*face, 2],
                           indices=[vertex, vertex+1, vertex+2], local=bits(x, y, z, 1),
                           world=bits(x+slot*2-1, y+2, z-4, 1)))
    count = len(order)
    result = dict(statistics=dict(sequence=1, tested=2, passed=2, requested=12, effective=count,
                                   dropped=12-count, overflow=int(count < 12), invalidInputs=0,
                                   numericFallbacks=0, invalidWorkItems=0),
                  fixed=fixed, list=[fixed[i][:] for i in order], checks=checks,
                  clip=bits(1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 0, -1, 0, 0, 1, 0))
    return result, slots, 12, count, 1, 2


class Evidence(unittest.TestCase):
    def test_orders(self):
        a, b = list(range(6)), list(range(6, 12))
        for order, position in ((a, None), (b, 4), (a+b, 10), (b+a, 4)):
            self.assertEqual(original(*prefix(order))["selected"], position)
        for order in (a[:3]+b[:3], b[::-1], a+a, a[:5]+[0]):
            with self.assertRaisesRegex(ValueError, "continuity|membership"):
                original(*prefix(order))

    def test_consumer(self):
        for key, forged in (("material", [0, 1]), ("map", 4), ("world", bits(0, 0, 0, 1)),
                            ("geometry", [0, 2]), ("instance", [1, 2]), ("indices", [0, 1, 2])):
            args = prefix(range(6, 12))
            args[0]["checks"][4][key] = forged
            with self.assertRaisesRegex(ValueError, "consumer|transform"):
                original(*args)
        self.assertEqual(original(*prefix(range(6, 12)))["selected"], 4)

    def test_no_poll(self):
        records = [dict(poll=0, deliveries=0), dict(sequence=1), dict(output=1),
                   dict(sequence=2), dict(output=2), dict(poll=2, deliveries=2),
                   dict(work=1, after=2), dict(work=2, after=2)]
        stream(records, 2, 1)
        for i, tag in enumerate(("sequence", "work", "reclaimed", "output", "linked", "bookmark",
                                 "firstView", "poll")):
            mixed = deepcopy(records)
            mixed[i][tag] = 1
            with self.assertRaisesRegex(ValueError, "one journal event tag"):
                stream(mixed, 2, 1)
        for changed in (records[:3]+[dict(poll=1, deliveries=0)]+records[3:],
                        records[:-1], records+[records[-1]], records[:-1]+[dict(work=2, after=1)]):
            with self.assertRaises(ValueError):
                stream(changed, 2, 1)

    def test_endpoint_scope(self):
        endpoint = "origo.foundry.v1.120.vulkan."+"a"*32+".8.1"
        registration(endpoint)
        with self.assertRaises(ValueError):
            live.registration(endpoint)
        with self.assertRaises(ValueError):
            registration(endpoint.replace("foundry", "viewer"))
        graph = dict(run="8", operation="1", graph="2", submission="3", point="1")
        selection = dict(schema="origo.selection/1", revision="1", primary=graph, output=None,
                         focus="primary", publication=dict(scene="1", sequence="2", revision="7"),
                         section=None)
        grant = dict(application="foundry", endpoint=endpoint, backend="vulkan", run="8",
                     schema=live.SCHEMA, status="ok", restricted=False, deviceGeneration="1",
                     selection=selection, manifestSha256="a"*64, cutoff="7", evictedThrough="0",
                     coverage="live")
        self.assertEqual(validate(live, endpoint, grant), grant)
        for field, wrong in (("application", "viewer"), ("backend", "d3d12"), ("run", "9"),
                             ("deviceGeneration", "2"), ("cutoff", 7), ("restricted", 0),
                             ("endpoint", endpoint.replace("a"*32, "b"*32))):
            with self.assertRaises(ValueError):
                validate(live, endpoint, dict(grant, **{field: wrong}))
        for change, state in ((dict(restricted=True), "restricted"), (dict(status="denied"), "denied"),
                              (dict(evictedThrough="2", coverage="expired"), "expired")):
            self.assertEqual(validate(live, endpoint, dict(grant, **change)), dict(status=state))

    def test_coverage(self):
        base = dict(run="1", coverage="complete", plan=dict(recording="r", ticks=[1], maps=12, rain=False),
                    views=[dict(live=2, focus=2, instance=[1, 1], state="available", statistics={"effective": 6})])
        changed = deepcopy(base)
        changed["run"] = "2"
        self.assertTrue(compare(base, changed)["sameCoverage"])
        changed["views"][0]["state"] = "budget-full"
        changed["views"][0].pop("statistics")
        result = compare(base, changed)
        self.assertFalse(result["sameCoverage"] or result["eligibleForTiming"])
        self.assertIsNotNone(result["firstCoverageGap"])
        with self.assertRaises(ValueError):
            compare(base, base)


if __name__ == "__main__":
    unittest.main()
