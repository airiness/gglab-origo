"""Synthetic acceptance controls for the continuous offscreen reader. No device."""

from collections import Counter
from copy import deepcopy
import json
from pathlib import Path
import sys
from tempfile import TemporaryDirectory
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parent))

from qualification import (Progress, check_times, cycle, duration_check, paired, schedule,
                           settings, validate_plan, verify, verify_batch)


def fixture():
    plan = settings(n=1, warm=1, capacity=8, objects=2)
    unit = dict(seq=1, scenePoint=3, outputPoint=4, revision=1, live=2, draws=12, triangles=24,
                C=8, admission=1, work=[2, 2, 12, 8, 4, 0], checked=8, upload=832, edits=2, age=0,
                prepareNs=10, editNs=1, submitNs=20, geometryBytes=432, waitNs=0)
    data = dict(first=1, count=1, t1=100, t2=200, t3=300, pending=[0, 0, 0], peakGroups=1,
                peakBytes=50096, peakTiming=0, units=[unit], delivered=1, missing=0,
                counts=dict(failed=0))
    return dict(workLimit=786528, maps=3072, depth=2), plan, data


# The measured graph has one fixed clear (48 groups), two slot-wide
# dispatches (8 each), finalization and three capacity-wide dispatches.
FIXED = ("Clear fixed work", "Build fixed work")
COMPACT = ("Clear compact work", "Append work", "Finalize work")
CHECKS = ("Clear work checks", "Consume work")
READS = ("Copy work counts", "Copy work bucket", "Copy work diagnostics")
DETAILS = ("Copy fixed work", "Copy compact work", "Copy work checks")
SCATTER = ("Scatter scene table (instances)", "Scatter scene table (material maps)")


def measured(run, seq):
    # Two stationary cubes after warm-up, C=8. Draws remain direct.
    unit = fixture()[2]["units"][0]
    names = ("Geometry Pass", *FIXED, *COMPACT, *CHECKS, *READS, *DETAILS)
    unit.update(seq=seq, scenePoint=2*seq, outputPoint=2*seq+1, revision=5,
                edits=0, upload=0, geometryBytes=0, execution=[run, seq, 2*seq-1, 2*seq],
                cpuTicks=[1]*5, gpuNs=100, passes=[[name, 1] for name in names],
                copies=50096, dispatches=7, groups=68)
    return unit


def recording(run=7):
    meta = dict(run=run, depth=2, workLimit=786528, maps=3072, slots=512,
                geometryLimit=16384, ticksPerSecond=10**9, startupNs=10000)
    # Each unit uses 10 ns for preparation (including 1 ns editing) and
    # 20 ns for submission. GPU time is deliberately larger than t1.
    warm = dict(first=1, count=8, t1=240, t2=800, t3=820, pending=[0, 0, 0],
                peakGroups=1, peakBytes=50096, peakTiming=1, delivered=8,
                missing=0, counts=dict(failed=0), units=[measured(run, i) for i in range(1, 9)])
    first = warm["units"][0]
    first.update(edits=2, upload=832, geometryBytes=432, copies=50608, dispatches=16, groups=146)
    initial = [f"{op} scene table ({table})" for op in ("Clear", "Scatter")
               for table in ("instances", "geometries", "materials", "material maps")]
    first["passes"][:0] = [[name, 1] for name in (*initial, "Clear geometry", "Upload geometry")]
    batch = dict(warm, first=9, count=1, t1=30, t2=100, t3=105, delivered=1,
                 tracked=0, trackedBytes=0, history=0, bookmarks=0, units=[measured(run, 9)])
    return [meta, warm, batch, dict(exportNs=5), dict(elapsedNs=930, closed=True)]


class Controls(unittest.TestCase):
    def test_damage(self):
        meta, plan, batch = fixture()
        original = deepcopy(batch)
        for item in [dict(draws=11), dict(outputPoint=2), dict(seq=True), dict(checked=7),
                     dict(work=[2, 2, 11, 8, 3, 0]), dict(work=[2, 2, 12, 7, 5, 0]),
                     dict(admission=0), dict(admission=2)]:
            data = deepcopy(batch)
            data["units"][0].update(item)
            with self.assertRaises(ValueError):
                verify_batch(meta, plan, data, 0, Progress())
        for item in [dict(t2=301), dict(units=[]), dict(pending=[1, 0, 0]), dict(peakGroups=3)]:
            with self.assertRaises(ValueError):
                verify_batch(meta, plan, dict(batch, **item), 0, Progress())
        self.assertEqual(verify_batch(meta, plan, original, 0, Progress())["checked"], 8)

    def test_distinct_outcomes(self):
        meta, plan, data = fixture()
        u = data["units"][0]
        u.update(C=0, work=[2, 2, 12, 0, 12, 0], checked=0)
        data["peakBytes"] = 49200
        result = verify_batch(meta, dict(plan, capacity=0), data, 0, Progress())
        self.assertEqual(result["D"], 12)
        del u["work"]
        data.update(delivered=0, peakGroups=0, peakBytes=0)
        u.update(admission=0)
        result = verify_batch(meta, dict(plan, capacity=0, inspection="off"), data, 0, Progress())
        self.assertNotIn("E", result)
        with self.assertRaisesRegex(ValueError, "peak groups"):
            verify_batch(meta, dict(plan, inspection="off", capacity=0),
                         dict(data, peakGroups=1), 0, Progress())

    def test_partial_coverage(self):
        meta, _, data, _, _ = recording()
        plan = settings(objects=2, capacity=8, timing=True, poll=4, n=3)
        units = [measured(7, i) for i in (9, 10, 11)]
        for age, unit in enumerate(reversed(units)):
            unit["age"] = age
        denied = units[-1]
        del denied["work"]
        denied.update(admission=2, checked=0, copies=0, passes=denied["passes"][:-6])
        data.update(count=3, units=units, peakTiming=3, peakBytes=100192, peakGroups=2,
                    delivered=2, missing=1, t1=90, t2=300, t3=310)
        for change in [dict(peakGroups=1), dict(peakBytes=50096), dict(peakTiming=2)]:
            with self.assertRaisesRegex(ValueError, "peak"):
                verify_batch(meta, plan, dict(data, **change), 8, Progress())
        self.assertEqual(verify_batch(meta, plan, data, 8, Progress())["missing"], 1)
        with self.assertRaisesRegex(ValueError, "refusal"):
            verify_batch(meta, plan, dict(data, units=[dict(denied, seq=9), *units[1:]]),
                         8, Progress())
        units[0]["age"] = 0
        with self.assertRaisesRegex(ValueError, "delivery"):
            verify_batch(meta, plan, data, 8, Progress())

    def test_cross_batch_and_clocks(self):
        with TemporaryDirectory() as tmp:
            root = Path(tmp)
            plan = settings(warm=8, n=1, objects=2, capacity=8, timing=True)
            (root/"plan.json").write_text(json.dumps(plan))

            def read_trial(rows):
                (root/"batches.jsonl").write_text("".join(json.dumps(v)+"\n" for v in rows))
                return verify(root)

            for reason, row, changes in [
                    ("timing owner", 0, dict(execution=[7, 9, 1, 2])),
                    ("timing owner", 0, dict(execution=[7, 9, 16, 18])),
                    ("revision", 0, dict(revision=4)),
                    ("edit outside", 0, dict(editNs=11)),
                    ("shorter", 0, dict(waitNs=1)),
                    ("peak groups", 1, dict(peakGroups=0)),
                    ("peak bytes", 2, dict(peakBytes=0)),
                    ("peak timing", 2, dict(peakTiming=0)),
                    ("shorter", 2, dict(t1=1, t2=1, t3=1)),
                    ("elapsed", 3, dict(exportNs=6)),
                    ("elapsed", 4, dict(elapsedNs=929))]:
                damaged = recording()
                (damaged[row] if row else damaged[2]["units"][0]).update(changes)
                with self.assertRaisesRegex(ValueError, reason):
                    read_trial(damaged)
            for run in (7, 8):
                result = read_trial(recording(run))
                self.assertEqual((result["run"], result["ns"]), (run, 100))

    def test_pairs(self):
        self.assertEqual(len(list(schedule("wide", 3))), 24)
        rows = [dict(run=i, complete=True, ns=110 if side == "B" else 100)
                for i, side in enumerate("ABBABAABABBA", 1)]
        for change in (dict(complete=False), dict(run=2), dict(ns=0)):
            with self.assertRaises(ValueError):
                paired([dict(rows[0], **change)]+rows[1:], 3)
        result = paired(rows, 3)
        self.assertEqual(result["ab"], result["ba"])
        self.assertEqual(result["interval"], [10., 10.])

    def test_long_is_not_short(self):
        second = 10**9
        for rounds, elapsed, last in ((32, 10, 9), (5400, 1800, 1799), (5400, 7200, 1799)):
            with self.assertRaises(ValueError):
                duration_check(rounds, elapsed*second, last*second, 7200, 1)
        duration_check(21600, 7201*second, 7200*second, 7200, 1)
        for change in (dict(seconds=True), dict(rounds=1), dict(phase=1), dict(timing=1)):
            with self.assertRaises(ValueError):
                validate_plan(dict(cycle(), **change))

    def test_rejected_readback_still_computes(self):
        # Cycle T3: 4 instance and 12 map updates, 14 live, C=7.
        meta = dict(run=7, ticksPerSecond=10**9, maps=3072, slots=512)
        names = (*SCATTER, "Geometry Pass", *FIXED, *COMPACT, *CHECKS)
        passes = [[name, 1] for name in names]
        unit = dict(seq=43, execution=[7, 43, 85, 86], cpuTicks=[1]*5, gpuNs=100,
                    C=7, admission=2, live=14, geometryBytes=0, upload=832, edits=4,
                    passes=passes, copies=0, dispatches=9, groups=70)

        def inspect(data):
            return check_times(data, meta, 43, 84, Counter(), "detailed", 12)

        damage = [dict(execution=[8, 43, 85, 86]), dict(execution=[7, 43, 1, 2]),
                  dict(dispatches=0, groups=0), dict(groups=69), dict(dispatches=8),
                  dict(copies=48), dict(upload=448)]
        damage.extend(dict(passes=passes[:i]+passes[i+1:]) for i in range(len(passes)))
        damage.extend(dict(passes=passes+[[name, 1]]) for name in (*DETAILS, *READS))
        for change in damage:
            with self.assertRaises(ValueError):
                inspect(dict(unit, **change))
        self.assertEqual(inspect(unit), 86)

    def test_non_consuming_graphs(self):
        meta = dict(run=7, ticksPerSecond=10**9, maps=3072, slots=512)
        for mode, live, capacity, names, copies, dispatches, groups in [
                ("off", 2, 8, (), 0, 0, 0),
                ("statistics", 2, 8, (*COMPACT, *READS), 48, 3, 10),
                ("detailed", 2, 0, (*FIXED, *COMPACT, *READS, DETAILS[0]), 49200, 5, 66),
                ("detailed", 0, 65, (*FIXED, *COMPACT, CHECKS[0], *READS, *DETAILS),
                 56480, 6, 69)]:
            unit = dict(seq=2, execution=[7, 2, 3, 4], cpuTicks=[1]*5, gpuNs=100,
                        edits=0, upload=0, geometryBytes=0, C=capacity, live=live,
                        admission=int(mode != "off"), copies=copies, dispatches=dispatches,
                        groups=groups, passes=[[name, 1] for name in ("Geometry Pass", *names)])
            self.assertEqual(check_times(unit, meta, 2, 2, Counter(), mode, 0), 4)
            unit["passes"].append(["Consume work", 1])
            with self.assertRaisesRegex(ValueError, "Consume work"):
                check_times(unit, meta, 2, 2, Counter(), mode, 0)


if __name__ == "__main__":
    unittest.main()
