"""Exercise the deployed package tools without a device."""

import hashlib
import json
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest
from unittest import mock

ROOT = Path(__file__).resolve().parents[4]
sys.path.insert(0, str(ROOT))

from src.rhi.tests import offscreen_recipe, run_clear_recipe
from src.rhi.tests.test_run_clear_recipe import CLEAR, DEBUG, SYNC, records


def generate(directory, backend="vulkan", stale=False, strict=True):
    """Run the actual RHI exporter against deterministic native diagnostics."""
    text = (records() + (SYNC if strict else "") if backend == "vulkan" else
            records("d3d12", offset=512, pitch=256, stale=stale) + (DEBUG if strict else ""))

    def launch(command, *, stdout, **kwargs):
        stdout.write(text.encode())
        return subprocess.CompletedProcess(command, 0)

    command = ["--exe", sys.executable, "--backend", backend, "--output", str(directory)]
    if strict:
        command.append("--strict-validation")
    with mock.patch.object(subprocess, "run", side_effect=launch):
        code = run_clear_recipe.main(command)
    if code != int(stale):
        raise AssertionError("Unexpected source verdict")
    if not stale:
        offscreen_recipe.verify(directory, CLEAR, strict=strict)


class Packages(unittest.TestCase):
    def setUp(self):
        scratch = tempfile.TemporaryDirectory()
        self.addCleanup(scratch.cleanup)
        self.root = Path(scratch.name)
        self.dest = self.root / "moved package"
        self.reader = self.root / "reader.pyz"
        shutil.copyfile(BUNDLE, self.reader)
        self.entry = self.dest / "manifest.json"

    def invoke(self, *command, status=0):
        result = subprocess.run(command, cwd=self.root, capture_output=True, timeout=15)
        self.assertEqual(result.returncode, status, (command, result.stdout, result.stderr))
        if status == 1:
            self.assertNotIn(b"Traceback", result.stderr)
        return result.stdout

    def verify(self, status=0, strict=True):
        return self.invoke(sys.executable, "-I", "-B", "-S", self.reader, self.dest,
                           *(["--strict-validation"] if strict else []), status=status)

    def check_both(self, status):
        self.invoke(TOOL, "inspect", self.dest, status=status)
        self.verify(status)

    def pack(self, **options):
        # Remove the source and recipe before either reader gets the new path.
        with tempfile.TemporaryDirectory(dir=self.root) as directory:
            origin = Path(directory)
            source = origin / "run"
            generate(source, **options)
            recipe = origin / "input.json"
            shutil.copyfile(CLEAR, recipe)
            self.invoke(TOOL, "pack-clear", source, recipe, origin / "archive")
            (origin / "archive").rename(self.dest)

    def test_publication(self):
        generate(self.root / "run")
        self.invoke(TESTS, self.root / "run", CLEAR, self.root)
        for name in ("cancel", "broken", "altered", "conflict"):
            with self.subTest(name=name):
                self.dest = self.root / name
                self.check_both(1)
        self.dest = self.root / "published"
        self.check_both(0)

    def test_relocation(self):
        self.pack(backend="d3d12")
        self.check_both(0)
        result = json.loads(self.verify())
        self.assertTrue(result["pixelsPassed"])
        self.assertEqual([item["matched"] for item in result["frames"]], [35, 35])
        self.assertEqual(result["validation"], "debug-layer")
        self.assertEqual(result["cutoff"], "2")

    def test_content_failure_is_publishable(self):
        self.pack(backend="d3d12", stale=True)
        self.assertIn(b"pixels=content-error", self.invoke(TOOL, "inspect", self.dest))
        result = json.loads(self.verify(3))
        self.assertFalse(result["pixelsPassed"])
        self.assertEqual(result["evidence"], "complete")
        self.assertEqual(result["frames"][1]["matched"], 0)

    def test_no_validation_cannot_claim_strict(self):
        self.pack(strict=False)
        self.verify(strict=False)
        self.verify(1)

    def test_untrusted_source_never_publishes(self):
        source = self.root / "raw"
        generate(source)
        receipt = source / "manifest.json"
        original = receipt.read_bytes()
        for case in ("running", "missing", "other-point", "bad-layout", "wrong-device"):
            with self.subTest(case=case):
                report = json.loads(original)
                if case == "running":
                    report["status"] = case
                elif case == "missing":
                    report["frames"].pop()
                elif case == "other-point":
                    report["frames"][1]["completion"]["value"] = 3
                elif case == "bad-layout":
                    report["frames"][0]["offsetBytes"] = 2**64 - 4
                else:
                    report["device"]["name"] = "Different GPU"
                receipt.write_text(json.dumps(report), encoding="utf-8")
                self.invoke(TOOL, "pack-clear", source, CLEAR, self.root / case, status=1)
                self.assertFalse((self.root / case / "manifest.json").exists())

    def test_manifest(self):
        self.pack()
        self.check_both(0)
        original = self.entry.read_bytes()
        # The strict option is a usage error on the other profile. Without it, both
        # readers must still reject the clear inventory as a measurement window.
        swapped = json.loads(original)
        swapped["profile"] = "measurement-window/1"
        self.entry.write_bytes(json.dumps(swapped).encode())
        self.invoke(TOOL, "inspect", self.dest, status=1)
        self.verify(1, strict=False)
        self.verify(2)
        for field, bad in (
                (("format",), "origo.capture/2"), (("profile",), "unknown"),
                (("cutoffDomain",), "history-position"),
                (("packageId",), ""), (("run", "id"), "wrong"), (("cutoff",), "1"),
                (("artifacts", 0, "sha256"), "0"*64), (("artifacts", 1, "id"), "red"),
                (("artifacts", 3, "path"), "../red.npy"), (("artifacts", 3, "path"), str(CLEAR)),
                (("artifacts", 3, "path"), "D:\\escape"), (("artifacts", 4, "bytes"), "269"),
                (("layout", "shape"), [5, 7, 2**63]), (("layout", "type"), "<u2"),
                (("layout", "rowBytes"), 28.0), (("evidence", 0, "id"), "readback-cyan"),
                (("evidence", 1, "point"), "1"), (("evidence", 0, "artifact"), "cyan"),
                (("evidence", 0, "offsetBytes"), "-1"), (("evidence", 0, "rowPitchBytes"), "256"),
                (("evidence", 0, "coverage"), "partial"), (("evidence", 1, "target"), "unknown/2"),
                (("evidence", 0, "verification"), "content-error"), (("recipe",), "missing")):
            with self.subTest(field=field, value=bad):
                manifest = json.loads(original)
                node = manifest
                for key in field[:-1]:
                    node = node[key]
                node[field[-1]] = bad
                self.entry.write_text(json.dumps(manifest), encoding="utf-8")
                self.check_both(1)
        self.entry.write_bytes(b'{"cutoff":"2",' + original[1:])
        self.check_both(1)
        self.entry.write_bytes(b'{"optionalNote":1,' + original[1:])
        self.check_both(0)
        self.entry.write_bytes(original + b" " * (256 * 1024))
        self.check_both(1)

    def replace(self, name, data):
        manifest = json.loads(self.entry.read_bytes())
        (self.dest / name).write_bytes(data)
        artifact = next(a for a in manifest["artifacts"] if a["path"] == name)
        artifact.update(bytes=str(len(data)), sha256=hashlib.sha256(data).hexdigest())
        if name == "receipt.json":
            manifest["run"]["id"] = artifact["sha256"]
        self.entry.write_text(json.dumps(manifest), encoding="utf-8")

    def test_rehashed(self):
        self.pack()
        path = self.dest / "red.npy"
        data = path.read_bytes()
        for wrong in (data[:-1], data + b"x", data[:-1] + b"\x00", data.replace(b"|u1", b"|i1"),
                      data.replace(b"5, 7", b"7, 5"), (self.dest / "cyan.npy").read_bytes()):
            with self.subTest(length=len(wrong)):
                self.assertNotEqual(data, wrong)
                self.replace("red.npy", wrong)
                self.check_both(1)
        self.replace("red.npy", data)
        self.check_both(0)
        cyan = (self.dest / "cyan.npy").read_bytes()
        self.replace("cyan.npy", data)
        self.replace("red.npy", cyan)
        self.check_both(1)
        self.replace("red.npy", data)
        self.replace("cyan.npy", cyan)
        self.check_both(0)
        receipt = (self.dest / "receipt.json").read_bytes()
        for value in (3, 2**64, True):
            report = json.loads(receipt)
            report["frames"][1]["completion"]["value"] = value
            self.replace("receipt.json", json.dumps(report).encode())
            self.check_both(1)
        self.replace("receipt.json", receipt)
        recipe = (self.dest / "recipe.json").read_bytes()
        self.replace("recipe.json", recipe.replace(b"255", b"254"))
        self.check_both(1)
        self.replace("recipe.json", recipe)
        self.check_both(0)
        path.unlink()
        self.check_both(1)

    def test_native_validation(self):
        self.pack()
        data = (self.dest / "native.log").read_bytes()
        self.replace("native.log", data + b"\ncompletion unconfirmed\n")
        self.verify(1)
        self.replace("native.log", data.replace(b"Synchronization", b"Missing"))
        self.verify(1)

    def test_large_points(self):
        self.pack()
        value = 2**64-1
        report = json.loads((self.dest / "receipt.json").read_bytes())
        report["frames"][1]["completion"]["value"] = value
        self.replace("receipt.json", json.dumps(report).encode())
        log = (self.dest / "native.log").read_bytes()
        self.replace("native.log", log.replace(b"frame 1 2 ", f"frame 1 {value} ".encode()))
        manifest = json.loads(self.entry.read_bytes())
        manifest["cutoff"] = manifest["evidence"][1]["point"] = str(value)
        self.entry.write_text(json.dumps(manifest), encoding="utf-8")
        self.check_both(0)
        self.assertEqual(json.loads(self.verify())["cutoff"], str(value))

    def test_escaping_link(self):
        self.pack()
        path = self.dest / "cyan.npy"
        outside = self.root / "outside"
        path.rename(outside)
        try:
            path.symlink_to(outside)
        except OSError:
            # Windows may lack symlink privilege. A directory at a file slot must also fail.
            path.mkdir()
        self.check_both(1)


if __name__ == "__main__":
    TOOL, TESTS, BUNDLE = (Path(arg).resolve() for arg in sys.argv[1:])
    unittest.main(argv=sys.argv[:1], verbosity=2)
