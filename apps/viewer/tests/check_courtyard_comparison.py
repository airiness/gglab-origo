"""Exercise the deployed comparator with independently packed CPU controls."""

import copy
import json
from pathlib import Path
import subprocess
import sys
import tempfile
from types import SimpleNamespace
import unittest


def offscreen_records():
    """Two untagged v5 frames with the fixed courtyard draws and no Work request."""
    control = delivery([])
    view = control["receipt"]
    # Fixed courtyard uploads on the first publication. The repeat reuses them all.
    geometry_bytes = 128 * 1024
    uploads = dict(tableBytes=2512, geometryUploads=5, geometryBytes=74664,
                   geometryDirectoryBytes=160, geometrySectionBytes=96, geometryPaddingBytes=24,
                   geometryClearBytes=geometry_bytes, geometryClearDispatches=1)

    def scene(point, initial):
        passes, commands = [], []
        if initial:
            # The clear writes one 16-byte record per thread in groups of 64.
            passes.append(dict(name="Clear geometry", index=0, kind=1,
                               accesses=[dict(resource=0, sources=[])]))
            commands.append({"pass": 0, "name": "Clear geometry", "accesses": [0],
                             "groups": [geometry_bytes // (16 * 64), 1, 1]})
        raster = len(passes)
        passes.append(dict(name="Geometry Pass", index=raster, kind=0,
                           accesses=[dict(resource=0, sources=[])]))
        for section in FIXED:
            slot, index = section["instanceSlot"], section["sectionIndex"]
            first, triangles = SECTIONS[INSTANCES[slot][0]][index][:2]
            inputs = dict(programId="71", variantId="89",
                          uint32=dict(instanceSlot=slot, sectionIndex=index, firstIndex=3 * first),
                          views=dict(geometryData=dict(access=0, offsetBytes=0,
                                                       sizeBytes=geometry_bytes, strideBytes=0)))
            commands.append({"pass": raster, "name": "Draw geometry section", "accesses": [0],
                             "inputs": inputs, "draw": dict(firstVertex=0, vertexCount=3 * triangles,
                                                            firstInstance=0, instanceCount=1)})
        return dict(point=point, runSchemaVersion=5, shaderInputs="available",
                    resources=[dict(name="Scene geometry")], passes=passes, commands=commands,
                    exports=[], synchronization="")

    def frame(sequence, point):
        initial = sequence == 1
        traffic = uploads if initial else dict.fromkeys(uploads, 0)
        name = "Composite scene color"
        accesses = [dict(resource=0, sources=[dict(importedRevision=sequence)]),
                    dict(resource=1, sources=[])]
        draw = dict(firstVertex=0, vertexCount=3, firstInstance=0, instanceCount=1)
        output = dict(point=point + 1, runSchemaVersion=5, exports=[], synchronization="",
                      resources=[dict(name="Scene Color"), dict(name="Offscreen output")],
                      passes=[dict(name=name, index=0, kind=0, accesses=accesses)],
                      commands=[{"name": name, "pass": 0, "accesses": [1, 0], "draw": draw}])
        return dict(event="courtyard-capture", repeat=not initial,
                    shot="overview", animationPhaseSeconds=0,
                    extent=view["extent"], worldToView=view["worldToView"], clearColor=view["clearColor"],
                    verticalFovRadians=view["verticalFovRadians"], nearPlaneMeters=view["nearPlaneMeters"],
                    directionalLight=view["directionalLight"], light=view["light"],
                    scene=1, sceneRevision=1, sceneSubmissionSequence=sequence, colorRevision=sequence,
                    sceneSubmissionPoint=point, outputSubmissionPoint=point + 1, draws=25, triangles=4250,
                    tableUploads=[9, 5, 8, 25] if initial else [0] * 4, geometryWorkStatus="None",
                    sceneGraph=scene(point, initial), outputGraph=output, **traffic)

    return [control["device"], frame(1, 1), frame(2, 3)]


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

        args = SimpleNamespace(geometry_work=None)

        def side(records):
            saved = json.dumps(records)
            # Use the same reader and publication roles as the packaged Viewer consumer.
            _, frames, _ = courtyard.verify_offscreen_records(records, "overview", args)
            self.assertTrue(json.dumps(records) == saved, "reader changed raw records")
            self.assertEqual(len(frames), 2)
            graphs = {}
            for event, frame in zip(("initial", "unchanged"), frames):
                graphs[event + "/primary"] = frame["sceneGraph"]
                graphs[event + "/output"] = frame["outputGraph"]
            return SimpleNamespace(case="viewer-courtyard", topology=["initial", "unchanged"],
                                   conditions={"inspection": None}, graphs=graphs)

        legacy = offscreen_records()
        tagged = copy.deepcopy(legacy)
        for frame in tagged[1:]:
            for graph in (frame["sceneGraph"], frame["outputGraph"]):
                graph["commandSchemaVersion"] = 1
                for cmd in graph["commands"]:
                    cmd["kind"] = "dispatch" if "groups" in cmd else "draw"
        # The original mismatch needed just one tagged composite in an otherwise old run.
        mixed = copy.deepcopy(legacy)
        mixed[1]["outputGraph"] = copy.deepcopy(tagged[1]["outputGraph"])
        saved = json.dumps([legacy, mixed, tagged])
        a = side(legacy)
        for records in (mixed, tagged):
            b = side(records)
            for left, right in ((a, b), (b, a)):
                report = compare_graphs(left, right)
                self.assertEqual(report["status"], "equivalent")
                self.assertEqual(report["events"].keys(), a.graphs.keys())
                for event in report["events"].values():
                    business = event["lanes"]["business"]
                    self.assertEqual(business["leftSha256"], business["rightSha256"])
        for records in (legacy, mixed, tagged):
            _, raw, _ = courtyard.verify_offscreen_delivery(records, "overview", args)
            self.assertTrue(json.dumps(raw) == json.dumps(records[1:]), "changed raw delivery")
        self.assertTrue(json.dumps([legacy, mixed, tagged]) == saved, "changed raw records")

        changed = copy.deepcopy(tagged)
        changed[1]["outputGraph"]["commands"][0]["draw"]["firstVertex"] += 1
        result = compare_graphs(a, side(changed))
        self.assertEqual(result["status"], "different")
        changes = result["events"]["initial/output"]["lanes"]["business"]["firstChanges"]
        self.assertEqual(changes["commands"]["left"][0]["draw"]["firstVertex"], 0)
        self.assertEqual(changes["commands"]["right"][0]["draw"]["firstVertex"], 1)

        for index, fields in ((0, dict(sceneProducer="mesh")), (1, dict(sceneProducer=False)),
                              (2, dict(sceneProducer="unknown")), (2, dict(mesh=dict(indirectDraws=0)))):
            damaged = copy.deepcopy(tagged)
            damaged[index].update(fields)
            with self.assertRaisesRegex(ValueError, "Direct courtyard producer"):
                side(damaged)
            self.assertEqual(compare_graphs(a, side(tagged))["status"], "equivalent")

        unlit = copy.deepcopy(tagged)
        unlit[1]["directionalLight"] = False
        del unlit[1]["light"]
        with self.assertRaisesRegex(ValueError, "lit Direct"):
            side(unlit)
        self.assertEqual(compare_graphs(a, side(tagged))["status"], "equivalent")

        draw = tagged[1]["outputGraph"]["commands"][0]
        dispatch = tagged[1]["sceneGraph"]["commands"][0]
        malformed = dict(draw, draw=dict(draw["draw"], firstVertex=False))
        for commands, reason in (([], "composite draw"), ([dispatch], "composite draw"),
                                 ([dict(draw, kind="unknown")], "command kind"),
                                 ([dict(draw, kind="dispatch")], "payload"),
                                 ([malformed], "draw arguments")):
            with self.subTest(commands=commands):
                damaged = copy.deepcopy(tagged)
                damaged[2]["outputGraph"]["commands"] = commands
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
    from courtyard_reference import FIXED, INSTANCES, SECTIONS
    from check_detailed import A, B, delivery, rejected
    unittest.main()
