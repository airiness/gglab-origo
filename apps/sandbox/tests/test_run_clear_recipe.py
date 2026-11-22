"""Verify the offscreen publication gate with synthetic child output, without a GPU."""

import json
from pathlib import Path
import subprocess
import tempfile
from types import SimpleNamespace
import unittest
from unittest import mock

from apps.sandbox.tools import run_clear_recipe as runner


SYNC = '[Vulkan Loader] INFO | LAYER: Inserted device layer "VK_LAYER_KHRONOS_validation"\n  - Synchronization\n'


class ClearRecipeTests(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.root = Path(temp.name)
        sandbox = self.root / "sandbox.exe"
        sandbox.write_bytes(b"test executable")
        self.args = SimpleNamespace(sandbox=sandbox, adapter=None, recipe=runner.DEFAULT_RECIPE,
                                    output=self.root / "run", verify=self.root / "run",
                                    strict_validation=True, row_alignment=None)

    def capture(self, diagnostics, stale=False):
        def run(command, *, env, stdout, **kwargs):
            if self.args.strict_validation:
                self.assertEqual(env["VK_KHRONOS_VALIDATION_VALIDATE_SYNC"], "true")
                self.assertEqual(env["VK_LOADER_LAYERS_ENABLE"], "VK_LAYER_KHRONOS_validation")
            records = [{"type": "device", "build": "test"}]
            for i in range(2):
                records.append({"type": "frame", "index": i, "width": 7, "height": 5, "format": "RGBA8_UNORM",
                                "graphicsTimelineValue": i + 1, "offsetBytes": 0, "rowPitchBytes": 28,
                                "bytes": ("ff0000ff" if i == 0 or stale else "00ffffff") * 35})
            for record in records:
                stdout.write(("ORIGO_CAPTURE " + json.dumps(record) + "\n").encode())
            stdout.write(diagnostics.encode())  # Include diagnostics emitted during native teardown.
            return subprocess.CompletedProcess(command, 0)

        with mock.patch.object(runner.subprocess, "run", side_effect=run):
            return runner.capture(self.args)

    def test_clean_strict_capture_requires_archived_evidence_even_on_offline_verify(self):
        self.assertEqual(self.capture(SYNC)["validation"]["status"], "passed")
        self.assertEqual(runner.verify(self.args)["status"], "passed")
        (self.args.output / "loader.log").write_text(SYNC + "Validation Error: synthetic\n", encoding="utf-8")
        with self.assertRaisesRegex(ValueError, "Validation Error"):
            runner.verify(self.args)

    def test_strict_rejects_correct_pixels_with_missing_layer_feature_or_dirty_log(self):
        for i, (log, message) in enumerate((("  - Synchronization\n", "Expected only"),
                                            (SYNC.splitlines()[0], "not reported enabled"),
                                            (SYNC + "VUID-test\n", "VUID-test"),
                                            (SYNC + "SYNC-HAZARD synthetic\n", "SYNC-HAZARD"))):
            with self.subTest(message=message):
                self.args.output = self.root / str(i)
                with self.assertRaisesRegex(ValueError, message):
                    self.capture(log)
                manifest = json.loads((self.args.output / "manifest.json").read_text())
                self.assertEqual(manifest["status"], "failed")
                self.assertEqual(manifest["stage"], "synchronization validation")
                self.assertEqual(manifest["validation"]["status"], "failed")
                self.assertEqual([f["comparison"]["matched"] for f in manifest["frames"]], [35, 35])

    def test_clean_validation_does_not_hide_pixel_failure(self):
        with self.assertRaisesRegex(ValueError, "cyan mismatch"):
            self.capture(SYNC, stale=True)
        manifest = json.loads((self.args.output / "manifest.json").read_text())
        self.assertEqual(manifest["status"], "failed")
        self.assertEqual(manifest["stage"], "cyan: compare")
        self.assertEqual(manifest["validation"]["status"], "passed")

    def test_capture_rejects_child_that_ignores_the_requested_row_alignment(self):
        self.args.row_alignment = 256
        with self.assertRaisesRegex(ValueError, "row pitch does not satisfy"):
            self.capture(SYNC)

    def test_verify_accepts_both_schema_versions_and_nothing_newer(self):
        self.assertEqual(self.capture(SYNC)["schemaVersion"], 2)
        manifest_path = self.args.output / "manifest.json"
        manifest = json.loads(manifest_path.read_text(encoding="utf-8"))
        for version, accepted in ((1, True), (2, True), (3, False)):
            with self.subTest(version=version):
                manifest["schemaVersion"] = version
                manifest_path.write_text(json.dumps(manifest), encoding="utf-8")
                if accepted:
                    self.assertEqual(runner.verify(self.args)["status"], "passed")
                else:
                    with self.assertRaisesRegex(ValueError, "Expected a completed run"):
                        runner.verify(self.args)

    def test_pixel_only_capture_needs_no_layer_but_is_not_strict_evidence(self):
        self.args.strict_validation = False
        self.assertEqual(self.capture("")["validation"]["status"], "not-checked")
        self.assertEqual(runner.verify(self.args)["status"], "passed")
        self.args.strict_validation = True
        with self.assertRaisesRegex(ValueError, "Expected a capture with passing"):
            runner.verify(self.args)


if __name__ == "__main__":
    unittest.main()
