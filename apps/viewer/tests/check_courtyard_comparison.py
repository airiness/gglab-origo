"""Exercise the deployed comparator with independently packed CPU controls."""

import copy
import json
from pathlib import Path
import subprocess
import sys
import tempfile
from types import SimpleNamespace
import unittest


class Comparison(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.root = Path(temp.name)

    def pack(self, name, doc):
        source, dest = self.root / (name + ".json"), self.root / name
        source.write_bytes(json.dumps(doc).encode())
        subprocess.run([TOOL, "pack-detailed", source, dest], check=True, capture_output=True, timeout=10)
        return dest

    def compare(self, a, b, expected, questions=("work",), label="report"):
        output = self.root / label
        command = [sys.executable, "-B", "-I", "-S", BUNDLE, a, b, "--output", output]
        for name in questions:
            command.extend(["--question", name])
        proc = subprocess.run(command, cwd=self.root, capture_output=True, timeout=15)
        self.assertEqual(proc.returncode, expected, (proc.stdout, proc.stderr))
        self.assertNotIn(b"Traceback", proc.stderr)
        if expected == 2 or (expected == 1 and not proc.stdout):
            return
        report = json.loads((output / "comparison.json").read_bytes())
        self.assertEqual(report["status"], json.loads(proc.stdout)["status"])
        return report

    def test_command_versions(self):
        from comparison_rules import compare_graphs

        def graph(point, name, command):
            access = dict(resource=0, sources=[dict(importedRevision=7)])
            return dict(point=point, runSchemaVersion=5, exports=[], synchronization="",
                        resources=[dict(name="Scene Color"), dict(name="Offscreen output")],
                        passes=[dict(name=name, index=0, kind=1, accesses=[access])],
                        commands=[{"name": name, "pass": 0, "accesses": [0], **command}])

        legacy = dict(sceneGraph=graph(1, "Geometry Pass", dict(groups=[1, 2, 3])),
                      outputGraph=graph(2, "Composite scene color", dict(
                          draw=dict(firstVertex=0, vertexCount=3, firstInstance=0, instanceCount=1))))
        saved = copy.deepcopy(legacy)
        tagged = copy.deepcopy(legacy)
        for role, kind in (("sceneGraph", "dispatch"), ("outputGraph", "draw")):
            tagged[role]["commandSchemaVersion"] = 1
            tagged[role]["commands"][0]["kind"] = kind

        def side(frame):
            courtyard.verify_graphs(frame["sceneGraph"], frame["outputGraph"], 1, 2, 7, "Offscreen output")
            return SimpleNamespace(case="viewer-courtyard", topology=["first"],
                                   conditions={"inspection": "statistics"},
                                   graphs=courtyard.comparison_frame(frame))

        a, b = side(legacy), side(tagged)
        for left, right in ((a, b), (b, a)):
            self.assertEqual(compare_graphs(left, right)["status"], "equivalent")
        self.assertEqual(legacy, saved)
        changed = copy.deepcopy(tagged)
        changed["outputGraph"]["commands"][0]["draw"]["firstVertex"] += 1
        result = compare_graphs(a, side(changed))
        self.assertEqual(result["status"], "different")
        changes = result["events"]["outputGraph"]["lanes"]["business"]["firstChanges"]
        self.assertEqual(changes["commands"]["right"][0]["draw"]["firstVertex"], 1)
        dispatch = tagged["sceneGraph"]["commands"]
        for commands, reason in (([], "composite draw"), (dispatch, "composite draw"),
                                 ([dict(dispatch[0], kind="unknown")], "command kind")):
            damaged = copy.deepcopy(tagged)
            damaged["outputGraph"]["commands"] = commands
            with self.assertRaisesRegex(ValueError, reason):
                side(damaged)
            self.assertEqual(compare_graphs(a, side(tagged))["status"], "equivalent")

    def test_reorder_and_loss(self):
        original = list(range(25))
        a = self.pack("reference", delivery(original))
        b_doc = delivery(B + [i for i in original if i not in B])
        # Each delivery must be attributable locally. Numeric receipts need not match.
        for key in ("receipt", "work"):
            b_doc[key].update(point=87, outputSubmissionPoint=91, sequence=2)
        b_doc["work"]["observedSequence"] = 2
        b = self.pack("reordered", b_doc)
        report = self.compare(a, b, 0)
        self.assertEqual(report["status"], "legal-reorder")
        self.assertNotEqual(report["left"]["packages"][0]["manifestSha256"],
                            report["right"]["packages"][0]["manifestSha256"])
        self.assertEqual(report["right"]["steps"][0]["receipt"]["point"], 87)
        # Replace one section with a second copy of another. Total still 25.
        c = self.pack("duplicate", delivery([4] + original[1:]))
        report = self.compare(a, c, 3, ("counts", "work"), "loss")
        self.assertEqual(report["questions"]["counts"]["status"], "equivalent")
        event = report["questions"]["work"]["events"]["selected-view"]
        self.assertEqual(event["status"], "different")
        self.assertEqual(sum(event["leftExcess"].values()), 1)
        self.assertEqual(sum(event["rightExcess"].values()), 1)
        self.assertIn([0, 4], event["rightIndices"].values())

    def test_prefix(self):
        a = self.pack("reference", delivery(A+B[:2]))
        b = self.pack("reversed", delivery(B+A[:2]))
        self.assertEqual(self.compare(a, b, 0)["status"], "legal-prefix")
        c = self.pack("interleaved", delivery(A[:4]+B[:4]))
        self.assertEqual(self.compare(a, c, 3, label="illegal")["status"], "different")
        d = self.pack("rejected", rejected(delivery(A+B[:2])))
        self.assertEqual(self.compare(a, d, 3, label="failure")["status"], "different")
        e = self.pack("zero", delivery([]))
        self.assertEqual(self.compare(a, e, 5, label="capacity")["status"], "incompatible")

    def test_scope_and_integrity(self):
        a = self.pack("first", delivery(A))
        b = self.pack("second", delivery(B))
        before = (a / "manifest.json").read_bytes()
        report = self.compare(a, b, 4, ("alignment", "work"))
        self.assertEqual(report["questions"]["alignment"]["status"], "insufficient")
        self.assertEqual(report["questions"]["work"]["status"], "legal-prefix")
        view = delivery(B)
        for key in ("work", "receipt"):
            view[key]["clearColor"][0] = 0.5
        self.assertEqual(self.compare(a, self.pack("view", view), 5, label="view-result")["status"],
                         "incompatible")
        self.compare(a, b, 2, label="first/inside")
        self.assertFalse((a / "inside").exists())
        self.assertIsNone(self.compare(a, b, 1))
        self.assertEqual(json.loads((self.root / "report/comparison.json").read_bytes()), report)
        (b / "detailed.json").write_bytes(b"{}")
        report = self.compare(a, b, 1, label="corrupt")
        self.assertEqual(report["right"]["review"], "invalid")
        (b / "detailed.json").unlink()
        self.assertEqual(self.compare(a, b, 4, label="missing")["right"]["review"], "missing")
        self.assertEqual(before, (a / "manifest.json").read_bytes())

    def test_consumer_positions(self):
        a, b = delivery(A), delivery(A)
        # Both consumers are within the reference tolerance. Their pairwise delta exceeds it.
        a["work"]["checks"][0]["localPosition"][0] -= 1.5e-6
        b["work"]["checks"][0]["localPosition"][0] += 1.5e-6
        result = self.compare(self.pack("a", a), self.pack("b", b), 3, ("resources",))
        self.assertEqual(result["status"], "out-of-tolerance")
        event = result["questions"]["resources"]["events"]["selected-view"]
        self.assertEqual(event["maximumAt"]["field"], "localPosition")
        self.assertAlmostEqual(event["maxAbsoluteDelta"], 3e-6)


if __name__ == "__main__":
    BUNDLE = Path(sys.argv.pop()).resolve()
    TOOL = BUNDLE.with_name("origo-capture" + (".exe" if sys.platform == "win32" else ""))
    sys.path.insert(0, str(BUNDLE))
    import run_courtyard_capture as courtyard
    sys.path.insert(0, str(Path(__file__).resolve().parent))
    from check_detailed import A, B, delivery, rejected
    unittest.main()
