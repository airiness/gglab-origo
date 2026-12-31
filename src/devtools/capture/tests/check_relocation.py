"""Move mixed archives out of the producer tree and check publication and attribution."""

import argparse
import hashlib
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parent))
from check_packages import CLEAR, generate


INTERRUPTED = 23
PROFILES = ("clear", "measurement")


def sources(root, failure=False):
    root.mkdir()
    generate(root / "run", backend="d3d12", stale=failure)
    recipe = shutil.copyfile(CLEAR, root / "recipe.json")
    window = json.loads(FIFO.read_bytes())
    if failure:
        window["summary"].update(stop="deadline", success=False)
    report = root / "window.json"
    report.write_bytes(json.dumps(window).encode())
    inputs = {"clear": [root / "run", recipe], "measurement": [report]}
    if "detailed" in PROFILES:
        work = delivery(A+B[:2])
        payload = root / "work.json"
        payload.write_bytes(json.dumps(rejected(work) if failure else work).encode())
        inputs["detailed"] = [payload]
    return inputs


def snapshot(root):
    return {p.relative_to(root): p.read_bytes() for p in root.rglob("*") if p.is_file()}


def replace(package, name, data):
    entry = package / "manifest.json"
    manifest = json.loads(entry.read_bytes())
    artifact = next(a for a in manifest["artifacts"] if a["path"] == name)
    artifact.update(bytes=str(len(data)), sha256=hashlib.sha256(data).hexdigest())
    if name == "detailed.json":
        manifest["run"]["id"] = artifact["sha256"]
    (package / name).write_bytes(data)
    entry.write_bytes(json.dumps(manifest).encode())


class Relocation(unittest.TestCase):
    def setUp(self):
        scratch = tempfile.TemporaryDirectory()
        self.addCleanup(scratch.cleanup)
        self.root = Path(scratch.name)
        self.reader = shutil.copyfile(BUNDLE, self.root / "reader.pyz")

    def invoke(self, *cmd, status=0):
        result = subprocess.run(cmd, cwd=self.root, capture_output=True, timeout=15)
        self.assertEqual(result.returncode, status, (cmd, result.stdout, result.stderr))
        self.assertNotIn(b"Traceback", result.stderr)
        return result.stdout

    def read(self, package, status=0, *, structural=True):
        inspection = self.invoke(TOOL, "inspect", package, status=int(structural and status == 1))
        output = self.invoke(sys.executable, "-I", "-B", "-S", self.reader, package, status=status)
        if status == 1:
            self.assertFalse(output)
            return
        result = json.loads(output)
        result.pop("verifyUs")
        self.assertIn(result["packageId"].encode(), inspection)
        return result

    def test_unicode_paths(self):
        def evidence(package):
            report = self.read(package)
            manifest = json.loads((package / "manifest.json").read_bytes())
            self.assertEqual(report.pop("packageId"), manifest.pop("packageId"))
            return report, manifest

        inputs = sources(self.root / "inputs")
        for profile, paths in inputs.items():
            with self.subTest(profile=profile):
                command = "pack-" + profile
                control = self.root / profile
                self.invoke(TOOL, command, *paths, control)
                expected = evidence(control)

                # Change each source, the publication directory and the relocated path separately.
                for index, path in enumerate(paths):
                    args = paths.copy()
                    args[index] = path.rename(path.with_name("输入 🧪 " + path.name))
                    dest = self.root / f"{profile}-{index}"
                    self.invoke(TOOL, command, *args, dest)
                    args[index].rename(path)
                    self.assertEqual(evidence(dest), expected)
                published = self.root / ("发布 🧪 " + profile)
                output = self.invoke(TOOL, command, *paths, published)
                self.assertIn(str(published), output.decode("utf-8"))
                moved = published.rename(self.root / ("归档 🧪 " + profile))
                self.assertEqual(evidence(moved), expected)

    def test_unicode_path_errors(self):
        missing = self.root / "缺失 🧪.json"
        bad_dest = self.root / "未创建 🧪" / "package"
        for source, dest, expected in (
                (missing, self.root / "unpublished", "Missing or linked file: " + missing.name),
                (FIFO, bad_dest, str(bad_dest))):
            with self.subTest(dest=dest):
                result = subprocess.run([TOOL, "pack-measurement", source, dest], cwd=self.root,
                                        capture_output=True, timeout=15)
                self.assertEqual(result.returncode, 1)
                self.assertFalse(result.stdout)
                self.assertIn(expected, result.stderr.decode("utf-8"))
                self.assertFalse(dest.exists())

    def test_interrupted_publication(self):
        inputs = sources(self.root / "inputs")
        for profile in PROFILES:
            with self.subTest(profile=profile):
                root = self.root / profile
                root.mkdir()
                flag = ["--detailed"] if profile == "detailed" else []
                self.invoke(TESTS, "--interrupt", *flag, *inputs[profile], root, status=INTERRUPTED)
                package = (root / "interrupted").rename(root / "moved staging")
                pending, entry = package / "manifest.pending", package / "manifest.json"
                self.assertTrue(pending.is_file())
                self.assertFalse(entry.exists())
                self.read(package, 1)
                before = snapshot(package)
                self.invoke(TOOL, "pack-" + profile, *inputs[profile], package, status=1)
                self.assertEqual(snapshot(package), before)

                # Reproduce the instant after the no-replace link and before unlinking pending.
                os.link(pending, entry)
                published = self.read(package)
                outside = root / "external"
                os.link(entry, outside)
                self.read(package, 1)
                pending.unlink()
                self.read(package, 1)
                shutil.copyfile(entry, pending)  # Equal bytes, unrelated file.
                self.read(package, 1)
                outside.unlink()
                pending.unlink()
                self.assertEqual(self.read(package), published)

                # Reimport the very same source without changing the first published package.
                before = snapshot(package)
                self.invoke(TOOL, "pack-" + profile, *inputs[profile], root / "retry")
                retry = self.read(root / "retry")
                self.assertNotEqual(retry.pop("packageId"), published.pop("packageId"))
                self.assertEqual(retry, published)
                self.assertEqual(snapshot(package), before)

    def test_relocation(self):
        packages = {}
        with tempfile.TemporaryDirectory(dir=self.root) as directory:
            origin = Path(directory)
            for failure in (False, True):
                inputs = sources(origin / str(failure), failure)
                for profile in PROFILES:
                    source = origin / "package"
                    self.invoke(TOOL, "pack-" + profile, *inputs[profile], source)
                    packages[profile, failure] = source.rename(self.root / f"moved {len(packages)}")

        before = {path: snapshot(path) for path in packages.values()}
        seen = set()
        for (profile, failure), package in packages.items():
            with self.subTest(profile=profile, failure=failure):
                result = self.read(package, 3 if failure else 0)
                seen.add(result["packageId"])
                if profile == "clear":
                    self.assertEqual([f["matched"] for f in result["frames"]],
                                     [35, 0 if failure else 35])
                elif profile == "measurement":
                    self.assertEqual(result["stop"], "deadline" if failure else "complete")
                    self.assertTrue(result["complete"] and result["businessValid"])
                else:
                    self.assertEqual((result["effectiveCount"], result["droppedCount"]), (8, 17))
                    self.assertEqual(result["producerRejected"], failure)
        self.assertEqual(len(seen), len(packages))

        self.check_references(packages)
        self.check_contents(packages)
        for path, data in before.items():
            self.assertEqual(snapshot(path), data)

    def check_references(self, packages):
        for index, profile in enumerate(PROFILES):
            with self.subTest(profile=profile):
                copy = shutil.copytree(packages[profile, False], self.root / ("links " + profile))
                entry = copy / "manifest.json"
                original = entry.read_bytes()
                manifest = json.loads(original)
                for artifact in manifest["artifacts"]:
                    path = copy / artifact["path"]
                    saved = path.read_bytes()
                    path.unlink()
                    self.read(copy, 1)
                    path.write_bytes(saved)
                # Point to a real artifact with valid bytes and digest from a different profile.
                other = packages[PROFILES[index-1], False]
                foreign = json.loads((other / "manifest.json").read_bytes())["artifacts"][0]
                shutil.copyfile(other / foreign["path"], copy / foreign["path"])
                manifest["evidence"][0]["artifact"] = foreign["id"]
                entry.write_bytes(json.dumps(manifest).encode())
                self.read(copy, 1)
                manifest = json.loads(original)
                manifest["artifacts"][0] = foreign
                entry.write_bytes(json.dumps(manifest).encode())
                self.read(copy, 1)

    def check_contents(self, packages):
        # Refresh file hashes. The independent verdict still depends on actual contents.
        clear = shutil.copytree(packages["clear", False], self.root / "edit clear")
        replace(clear, "cyan.npy", (packages["clear", True] / "cyan.npy").read_bytes())
        self.read(clear, 1)
        window = shutil.copytree(packages["measurement", False], self.root / "edit measurement")
        report = json.loads((window / "measurement.json").read_bytes())
        report["summary"]["success"] = False
        replace(window, "measurement.json", json.dumps(report).encode())
        self.read(window, 1, structural=False)
        if "detailed" in PROFILES:
            self.check_detailed(packages)

    def check_detailed(self, packages):
        detailed = shutil.copytree(packages["detailed", False], self.root / "edit detailed")
        work = delivery(A+B[:2])
        work["work"]["checks"] = delivery(B+A[:2])["work"]["checks"]
        replace(detailed, "detailed.json", json.dumps(work).encode())
        self.assertIn("contentError", self.read(detailed, 3))

        # A consistent change of input needs an expectation outside the package.
        altered = delivery(A+B[:2])
        altered["device"]["adapter"]["name"] = "Other GPU"
        replace(detailed, "detailed.json", json.dumps(altered).encode())
        result = self.read(detailed)
        self.assertEqual(result["device"], "Other GPU")
        self.assertNotEqual(result["run"], self.read(packages["detailed", False])["run"])


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("files", nargs=4, type=Path, metavar="path")
    parser.add_argument("--viewer-tests", type=Path)
    args = parser.parse_args()
    TOOL, TESTS, BUNDLE, FIFO = (path.resolve() for path in args.files)
    if args.viewer_tests:
        sys.path[:0] = [str(args.viewer_tests.resolve()), str(BUNDLE)]
        from check_detailed import A, B, delivery, rejected
        PROFILES += ("detailed",)
    unittest.main(argv=sys.argv[:1], verbosity=2)
