"""Exercise the frozen window profile without a Viewer build, device or current producer."""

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
