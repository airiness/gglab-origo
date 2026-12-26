"""Exercise the frozen window profile without a Viewer build, device or current producer."""

import copy
import hashlib
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest


MAX_REPORT_BYTES = 16 * 1024 * 1024
FIFO_KEY = b"9084197206972457703,1,11,16,12,13,14,15\n"


def window_pair():
    # Keep equal timings, but put the later operation first in both file and lexical order.
    report = json.loads(FIFO.read_bytes())
    report["header"].update(target=2, attempts=4)
    first, = report["members"]
    second = copy.deepcopy(first)
    second.update(operation="101", step="17", sequence="34", color="36", producerColor="36",
                  producerPoint="70", hostStartNs=str(int(first["hostStartNs"]) + int(first["hostIntervalNs"])))
    second["sceneGraph"].update(graph="102", submission="103", point="70", page="5", collected="18")
    second["outputGraph"].update(graph="104", submission="105", point="71", page="6", collected="19")
    report["members"].insert(0, second)
    summary = report["summary"]
    summary["members"] = 2
    for states in summary["states"].values():
        state, = states
        states[state] = 2
    for metric in ("cpuNs", "sceneNs", "outputNs"):
        summary[metric].update(count=2, p95Operation="101", maxOperation="101")
    return report


def work_window(capacity, effective, *, requested=5, scene="courtyard"):
    report = json.loads(FIFO.read_bytes())
    row, = report["members"]
    report["header"]["workload"].update(scene=scene, inspection="Statistics", capacity=capacity,
                                         workBudgetBytes="96")
    report["header"]["requireWork"] = True
    row["work"].update(state="available", capacity=capacity, frustumCulling=True,
                       collected=row["step"], collectedNs=row["sceneGraph"]["collectedNs"],
                       tested=2 if scene == "raster-fixture" else 3, passed=2, requested=requested,
                       effective=effective, dropped=requested - effective, overflow=int(effective < requested),
                       invalidInputs=0, invalidWorkItems=0, numericFallbacks=0)
    summary = report["summary"]
    summary["states"]["work"] = {"available": 1}
    summary.update(sceneAndWork=1, zeroWorkExcluded=int(not effective))

    def ranked(value):
        op = row["operation"]
        return dict(count=1, p50=value, p95=value, max=value, p50Operation=op, p95Operation=op, maxOperation=op)

    summary["effectiveItems"] = ranked(effective)
    if effective:
        summary["sceneNsPerEffectiveItem"] = ranked(summary["sceneNs"]["max"] / effective)
    return report


class Measurement(unittest.TestCase):
    def setUp(self):
        scratch = tempfile.TemporaryDirectory()
        self.addCleanup(scratch.cleanup)
        self.root = Path(scratch.name)
        self.reader = self.root / "reader.pyz"
        shutil.copyfile(BUNDLE, self.reader)
        self.package = self.root / "renamed archive"
        self.report = self.package / "measurement.json"
        self.entry = self.package / "manifest.json"

    def invoke(self, *command, status=0):
        result = subprocess.run(command, cwd=self.root, capture_output=True, timeout=30)
        self.assertEqual(result.returncode, status, (command, result.stdout, result.stderr))
        if status in (1, 2):
            self.assertTrue(result.stderr)
            self.assertNotIn(b"Traceback", result.stderr)
            self.assertFalse(result.stdout)
        return result.stdout

    def pack(self, data):
        with tempfile.TemporaryDirectory(dir=self.root) as directory:
            source = Path(directory) / "window.json"
            source.write_bytes(data)
            first = Path(directory) / "package"
            output = self.invoke(TOOL, "pack-measurement", source, first)
            self.assertIn(b"statistics=unverified", output)
            first.rename(self.package)
        self.assertEqual(self.report.read_bytes(), data)

    def read(self, *options, status=0):
        return self.invoke(sys.executable, "-I", "-B", "-S", self.reader, self.package,
                           *options, status=status)

    def reject(self):
        self.invoke(TOOL, "inspect", self.package, status=1)
        self.read(status=1)

    def replace(self, data):
        self.report.write_bytes(data)
        manifest = json.loads(self.entry.read_bytes())
        manifest["artifacts"][0].update(bytes=str(len(data)), sha256=hashlib.sha256(data).hexdigest())
        self.entry.write_bytes(json.dumps(manifest).encode())

    def test_legacy_window(self):
        self.pack(FIFO.read_bytes())
        inspection = self.invoke(TOOL, "inspect", self.package)
        self.assertIn(b"statistics=unverified", inspection)
        self.assertNotIn(b"pixels=", inspection)
        result = json.loads(self.read())
        self.assertEqual(result["run"], {"scope": "native", "id": "9084197206972457703"})
        self.assertEqual(result["cutoffDomain"], "history-position")
        self.assertEqual(result["cutoff"], "11")
        self.assertEqual(result["memberSetSha256"], hashlib.sha256(FIFO_KEY).hexdigest())
        self.assertEqual(result["windowConditions"], "framePacing=uncapped, targetHz=none, "
                         "vsyncRequested=unknown, presentMode=fifo")
        self.assertNotIn("pixelsPassed", result)
        self.read("--strict-validation", status=2)
        self.invoke(TOOL, "pack-measurement", FIFO, status=2)
        self.invoke(TOOL, "pack-measurement", FIFO, self.root / "again")
        another = json.loads((self.root / "again/manifest.json").read_bytes())
        original = json.loads(self.entry.read_bytes())
        self.assertNotEqual(another.pop("packageId"), original.pop("packageId"))
        self.assertEqual(another, original)

    def test_window_start(self):
        self.pack(FIFO.read_bytes())
        report = json.loads(FIFO.read_bytes())
        for sequence in ("30", "31", "32", "34"):
            with self.subTest(sequence=sequence):
                report["members"][0]["sequence"] = sequence
                self.replace(json.dumps(report).encode())
                self.reject()
        # A wrapped warm-up end must not make a low sequence look contiguous.
        report["header"]["workload"]["startSequence"] = str(2**64 - 1)
        report["members"][0]["sequence"] = "2"
        self.replace(json.dumps(report).encode())
        self.reject()

    def test_window_publications(self):
        report = window_pair()
        self.pack(json.dumps(report).encode())
        self.invoke(TOOL, "inspect", self.package)
        self.read()
        for change in (dict(sequence="32"), dict(sequence="33"), dict(sequence="35"), dict(scene="2")):
            with self.subTest(change=change):
                altered = copy.deepcopy(report)
                altered["members"][0].update(change)
                self.replace(json.dumps(altered).encode())
                self.reject()

    def test_window_output_can_skip_scene(self):
        report = window_pair()
        report["header"].update(anchor="output-submission", attempts=5, failedAttempts=1)
        second, first = report["members"]
        second.update(step="18", sequence="35", color="37", producerColor="37",
                      hostStartNs=str(int(first["hostStartNs"]) + 2 * int(first["hostIntervalNs"])))
        self.pack(json.dumps(report).encode())
        self.invoke(TOOL, "inspect", self.package)
        self.read()

    def test_window_output_requires_scene(self):
        report = window_pair()
        report["header"].update(anchor="operation", requireSceneTime=False)
        self.pack(json.dumps(report).encode())
        _, first = report["members"]
        # Retain the attempted graph IDs so the archive member key remains unchanged.
        scene = first["sceneGraph"]
        first["sceneGraph"] = dict(graph=scene["graph"], submission=scene["submission"], device="0",
                                   queue=0, point="0", attempt="rejected", requested="graph", actual="off",
                                   issue=0, state="rejected", failure="none", collected="0", collectedNs="0")
        first.update(valid=False, scene="0", sequence="0", revision="0", color="0", producerColor="0",
                     producerPoint="0", draws="0", triangles="0", extent=[0, 0])
        summary = report["summary"]
        summary.update(success=False, businessValid=False, excluded=1)
        summary["states"]["scene"] = {"available": 1, "rejected": 1}
        for metric in ("cpuNs", "sceneNs", "outputNs"):
            summary[metric].update(count=1, p50Operation="101")
        self.replace(json.dumps(report).encode())
        self.reject()

    def test_window_work_counts(self):
        self.pack(json.dumps(work_window(4, 4)).encode())
        for capacity, effective in ((4, 4), (0, 0), (5, 5), (8, 5), (None, 5)):
            with self.subTest(capacity=capacity):
                self.replace(json.dumps(work_window(capacity, effective)).encode())
                self.invoke(TOOL, "inspect", self.package)
                self.read()
        # Each report still has internally consistent ranks and coverage.
        for capacity in (8, 5, 3, None):
            with self.subTest(false_truncation=capacity):
                self.replace(json.dumps(work_window(capacity, 4)).encode())
                self.reject()
        for change in (dict(passed=0), dict(tested=6, passed=6), dict(numericFallbacks=3),
                       dict(invalidInputs=1), dict(invalidWorkItems=1), dict(overflow=0), dict(dropped=0)):
            with self.subTest(change=change):
                report = work_window(4, 4)
                report["members"][0]["work"].update(change)
                self.replace(json.dumps(report).encode())
                self.reject()

    def test_window_material_map_limits(self):
        self.pack(json.dumps(work_window(4, 4)).encode())
        for scene, limit in (("courtyard", 25), ("raster-fixture", 4)):
            # A small list can truncate a legal request. Auto covers the entire scene.
            for capacity in (limit, limit - 1, None):
                with self.subTest(scene=scene, capacity=capacity):
                    report = work_window(capacity, limit if capacity is None else capacity,
                                         requested=limit, scene=scene)
                    self.replace(json.dumps(report).encode())
                    self.invoke(TOOL, "inspect", self.package)
                    self.read()
            for capacity, requested, effective in ((limit + 1, limit, limit),
                                                    (limit - 1, limit + 1, limit - 1),
                                                    (None, limit + 1, limit + 1)):
                with self.subTest(scene=scene, capacity=capacity, requested=requested):
                    report = work_window(capacity, effective, requested=requested, scene=scene)
                    self.replace(json.dumps(report).encode())
                    self.reject()

    def test_window_rejected_operation(self):
        report = window_pair()
        report["header"]["anchor"] = "operation"
        second, first = report["members"]
        # Neither operation warm-up nor a rejected attempt guarantees a scene submission.
        second["sequence"] = "31"
        unsubmitted = dict(graph="0", submission="0", device="0", queue=0, point="0", attempt="started",
                           requested="graph", actual="off", issue=0, state="not-selected", failure="none",
                           collected="0", collectedNs="0")
        first.update(valid=False, scene="0", sequence="0", revision="0", color="0", producerColor="0",
                     producerPoint="0", draws="0", triangles="0", extent=[0, 0],
                     presentation="no-output", attempt="rejected", sceneGraph=unsubmitted, outputGraph=unsubmitted)
        summary = report["summary"]
        original_cpu = dict(summary["cpuNs"])
        summary.update(complete=False, success=False, missingRequired=1, excluded=1, businessValid=False)
        summary["cpuNs"].update(count=1, p50Operation="101")
        for name in ("scene", "output"):
            summary["states"][name] = {"available": 1, "not-selected": 1}
            summary[name + "Ns"].update(count=1, p50Operation="101")
        self.pack(json.dumps(report).encode())
        self.invoke(TOOL, "inspect", self.package)
        self.read(status=3)
        for change in (dict(valid=True), dict(scene="1"), dict(sequence="31"), dict(revision="22"),
                       dict(color="35"), dict(acquireSkip="timeout")):
            with self.subTest(change=change):
                altered = copy.deepcopy(report)
                altered["members"][1].update(change)
                if change.get("valid"):
                    altered["summary"].update(excluded=0, businessValid=True, cpuNs=original_cpu)
                self.replace(json.dumps(altered).encode())
                self.reject()
        for state in ("available", "budget-full"):
            with self.subTest(work=state):
                altered = copy.deepcopy(report)
                rejected = altered["members"][1]
                if state == "available":
                    rejected["work"] = work_window(4, 4)["members"][0]["work"]
                else:
                    rejected["work"]["state"] = state
                altered["summary"]["states"]["work"] = {"not-selected": 1, state: 1}
                self.replace(json.dumps(altered).encode())
                self.reject()
        second["sequence"] = "30"
        self.replace(json.dumps(report).encode())
        self.reject()

    def test_deadline_takes_precedence(self):
        report = json.loads(FIFO.read_bytes())
        report["summary"].update(stop="deadline", success=False)
        self.pack(json.dumps(report).encode())
        result = json.loads(self.read(status=3))
        self.assertTrue(result["complete"] and result["businessValid"])
        self.assertEqual(result["stop"], "deadline")
        self.assertFalse(result["success"])

    def test_publication(self):
        self.invoke(TESTS, FIFO, self.root)
        for name in ("cancel", "broken", "altered", "conflict"):
            with self.subTest(name=name):
                self.package = self.root / name
                self.reject()
        self.package = self.root / "published"
        self.assertEqual((self.package / "measurement.json").read_bytes(), FIFO.read_bytes())
        self.assertTrue(json.loads(self.read())["success"])

    def test_budget(self):
        # Identical JSON values, with whitespace taking the file to the limit and one byte past.
        data = FIFO.read_bytes().ljust(MAX_REPORT_BYTES)
        self.pack(data)
        self.invoke(TOOL, "inspect", self.package)
        self.assertTrue(json.loads(self.read())["success"])
        self.replace(data + b" ")
        self.reject()
        self.invoke(TOOL, "pack-measurement", self.report, self.root / "large", status=1)

    def test_projection(self):
        self.pack(FIFO.read_bytes())
        original = self.entry.read_bytes()
        for path, value in ((("profile",), "offscreen-clear/1"), (("profile",), "measurement-window/2"),
                            (("run", "scope"), "import"), (("cutoffDomain",), "graphics-point"),
                            (("evidence", 0, "dictionary"), "2"), (("evidence", 0, "artifact"), "unknown"),
                            (("evidence", 0, "members"), True), (("evidence", 0, "stop"), "stopped"),
                            (("artifacts", 0, "path"), "../measurement.json"),
                            (("artifacts", 0, "encoding"), "origo.measurement/2"),
                            (("artifacts", 0, "bytes"), "1")):
            with self.subTest(path=path, value=value):
                manifest = json.loads(original)
                node = manifest
                for key in path[:-1]:
                    node = node[key]
                node[path[-1]] = value
                self.entry.write_bytes(json.dumps(manifest).encode())
                self.reject()
        manifest = json.loads(original)
        del manifest["cutoffDomain"]
        self.entry.write_bytes(json.dumps(manifest).encode())
        self.reject()
        self.entry.write_bytes(original)
        self.report.unlink()
        self.reject()

    def test_invalid_reports(self):
        original = FIFO.read_bytes()
        self.pack(original)
        partial = self.root / "window.json.partial"
        partial.write_bytes(original)
        self.invoke(TOOL, "pack-measurement", partial, self.root / "partial", status=1)
        for version in (1, 2, 4):
            report = json.loads(original)
            report["header"]["schema"] = f"origo.measurement/{version}"
            self.replace(json.dumps(report).encode())
            self.reject()
            self.invoke(TOOL, "pack-measurement", self.report, self.root / "old", status=1)
        for case, data in (("summary", json.dumps(json.loads(original)["summary"]).encode()),
                           ("truncated", original[:len(original)//2]), ("trailing", original + b"\0x"),
                           ("duplicate", b'{"header":{},' + original[1:]),
                           ("deep", b'{"x":' + b'['*32 + b']'*32 + b',' + original[1:]),
                           ("nonfinite", b'{"x":1e999,' + original[1:]),
                           ("nan", b'{"x":NaN,' + original[1:]),
                           ("dense", b'{"x":[' + b'0,'*999999 + b'0],' + original[1:])):
            with self.subTest(case=case):
                self.replace(data)
                self.reject()
                self.invoke(TOOL, "pack-measurement", self.report, self.root / case, status=1)
                self.assertFalse((self.root / case / "manifest.json").exists())

    def test_linked_payload(self):
        self.pack(FIFO.read_bytes())
        outside = self.root / "outside.json"
        self.report.rename(outside)
        os.link(outside, self.report)
        self.reject()
        self.report.unlink()
        try:
            self.report.symlink_to(outside)
        except OSError as error:
            self.skipTest(f"Symbolic links unavailable: {error}")
        self.reject()
        self.invoke(TOOL, "pack-measurement", self.report, self.root / "linked", status=1)


if __name__ == "__main__":
    TOOL, TESTS, BUNDLE, FIFO = (Path(arg).resolve() for arg in sys.argv[1:])
    unittest.main(argv=sys.argv[:1], verbosity=2)
