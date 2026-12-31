"""Exercise the deployed comparator with independently packed CPU controls."""

from pathlib import Path
import sys
import tempfile
from types import SimpleNamespace
import unittest


class Comparison(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.root = Path(temp.name)

    def test_pixels_and_threshold(self):
        # Test the arithmetic from the installed bundle independently of the archive reader.
        from comparison_rules import compare_images
        from comparison_sources import Side
        a, b = Side(self.root), Side(self.root)
        a.images["composite"] = (2, 1, 3, bytes([5, 6, 7, 128, 0, 1]))
        b.images["composite"] = (2, 1, 3, bytes([5, 6, 7, 128, 42, 1]))
        for label, limit, expected in (("unset", None, "insufficient"), ("strict", 41, "out-of-tolerance"),
                                       ("inclusive", 42, "equivalent")):
            dest = self.root / label
            dest.mkdir()
            image = compare_images(a, b, limit, dest)["images"]["composite"]
            self.assertEqual(image["status"], expected)
            self.assertEqual(image["changedPixels"], 1)
            self.assertEqual(image["maximumAt"], dict(x=1, y=0, channel="G", left=0, right=42))
            self.assertEqual((dest / image["diff"]).read_bytes(), b"P6\n2 1\n255\n" + bytes([0]*3+[42]*3))

    def test_same_dispatch_different_argument(self):
        from comparison_rules import normalize_graph
        graph = dict(passes=[dict(name="Finalize work", index=0, kind=1, accesses=[])],
                     resources=[], exports=[], synchronization="", commands=[
                         {"name": "Finalize", "pass": 0, "groups": [1, 1, 1],
                          "inputs": {"programId": "81", "variantId": "82", "uint32": {"capacity": 8}}}])
        a = normalize_graph(graph)
        graph["commands"][0]["inputs"]["uint32"]["capacity"] = 0
        b = normalize_graph(graph)
        self.assertEqual(a["business"], b["business"])
        self.assertNotEqual(a["observation"], b["observation"])

    def test_shader_selection(self):
        from comparison_rules import compare_graphs

        def side(inputs):
            graph = dict(passes=[dict(name="Geometry", index=0, kind=1, accesses=[])],
                         resources=[], exports=[], synchronization="", commands=[
                             {"name": "Draw geometry section", "pass": 0, "inputs": inputs}])
            return SimpleNamespace(case="viewer-courtyard", topology=["primary"],
                                   conditions={"inspection": "statistics"}, graphs={"primary": graph})

        inputs = dict(programId=str(2**64 - 1), variantId="42", uint32={"sectionIndex": 1})
        left = side(inputs)
        self.assertEqual(compare_graphs(left, side(dict(inputs)))["status"], "equivalent")
        for key in ("programId", "variantId"):
            with self.subTest(key=key):
                result = compare_graphs(left, side({**inputs, key: "9"}))
                self.assertEqual(result["status"], "different")
                lane = result["events"]["primary"]["lanes"]["business"]
                self.assertNotEqual(lane["leftSha256"], lane["rightSha256"])
                change = lane["firstChanges"]["commands"]
                self.assertEqual(change["left"][0]["inputs"][key], inputs[key])
                self.assertEqual(change["right"][0]["inputs"][key], "9")
                missing = dict(inputs)
                del missing[key]
                with self.assertRaises(ValueError):
                    compare_graphs(side(missing), side(missing))
                with self.assertRaises(ValueError):
                    compare_graphs(left, side({**inputs, key: str(2**64)}))

    def test_measurement_work_follows_local_operation_order(self):
        from comparison_rules import compare_work
        from comparison_sources import Side

        # Isolate attribution after verification. Full courtyard windows normally
        # have identical counters, which would hide a swap between members.
        def member(operation, count):
            graph = dict(point="1", state="available")
            work = (dict(state="read-failed") if count is None else
                    dict(state="available", requested=count, effective=count, dropped=0, overflow=0))
            return dict(operation=str(operation), sequence=str(operation), sceneGraph=graph,
                        outputGraph=graph, work=work)

        def window(members):
            side = Side(self.root)
            header = dict.fromkeys(("warmup", "target", "anchor", "requireOutputTime", "deadlineMs",
                                    "requireSceneTime", "requireWork", "dictionary", "budgetBytes",
                                    "cpuClock", "collectionClock", "maxAttempts"))
            header.update(device={}, mode="all", workload=dict(event="courtyard-benchmark", shot="overview",
                          extent=[1920, 1080], capacity=25, inspection="Statistics"))
            verdict = dict(members=len(members), targetMembers=len(members), memberSetSha256="", cutoff="1",
                           stop="complete")
            side.measured(verdict, dict(header=header, members=members))
            return side

        left = window([member(2, 7), member(10, None), member(21, 9)])
        right = window([member(120, None), member(300, 8), member(40, 7)])
        events = compare_work(left, right, False)["events"]
        self.assertEqual([events[str(i)]["status"] for i in (1, 2, 3)],
                         ["equivalent", "insufficient", "different"])
        self.assertEqual(events["3"]["right"]["effectiveCount"], 8)
        self.assertEqual(right.ref["window"]["missing"], [
            dict(index=0, member=2, operation="120", role="work", state="read-failed")])


if __name__ == "__main__":
    BUNDLE = Path(sys.argv.pop()).resolve()
    sys.path.insert(0, str(BUNDLE))
    unittest.main()
