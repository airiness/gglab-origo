"""Verify offscreen capture publication and NPY export without a GPU."""

import io
import json
from pathlib import Path
import subprocess
import tempfile
from types import SimpleNamespace
import unittest
from unittest import mock

from apps.sandbox.tests import run_triangle_smoke
from apps.sandbox.tools import run_clear_recipe as runner


SYNC = '[Vulkan Loader] INFO | LAYER: Inserted device layer "VK_LAYER_KHRONOS_validation"\n  - Synchronization\n'
D3D12 = ("ORIGO_D3D12_VALIDATION probe checked 0\n"
         "ORIGO_D3D12_VALIDATION device allowed warning 820 no optimized clear value\n"
         "ORIGO_D3D12_VALIDATION device checked 1\n"
         "ORIGO_D3D12_VALIDATION dxgi checked 0\n")
LUID = "89ea000000000000"


class RowExportTests(unittest.TestCase):
    def test_npy_export_respects_offset_pitch_and_channel_order(self):
        source = bytes.fromhex("eeeeeeee 01020304 05060708 eeeeeeee "
                               "11121314 15161718 eeeeeeee")
        encoded = io.BytesIO()
        runner.write_rgba8_npy(encoded, source, width=2, height=2, offset=4, row_pitch=12)
        encoded.seek(0)
        self.assertEqual(runner.read_rgba8_npy(encoded, width=2, height=2),
                         bytes.fromhex("01020304 05060708 11121314 15161718"))


class ClearRecipeTests(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.root = Path(temp.name)
        sandbox = self.root / "sandbox.exe"
        sandbox.write_bytes(b"test executable")
        self.args = SimpleNamespace(sandbox=sandbox, adapter=None, recipe=runner.DEFAULT_RECIPE,
                                    output=self.root / "run", verify=self.root / "run",
                                    strict_validation=True, row_alignment=None, backend="vulkan")

    def capture(self, diagnostics, stale=False, luid=LUID, offset=None, *, launch_from_path=False):
        def run(command, *, env, stdout, **kwargs):
            d3d12 = self.args.backend == "d3d12"
            self.assertEqual(command[-2:], ["--backend", self.args.backend])
            if launch_from_path:
                self.assertEqual(command[0], self.args.sandbox.name)
                self.assertEqual(Path(kwargs["executable"]), self.args.sandbox.resolve())
                self.assertEqual(kwargs["cwd"], self.args.output.resolve())
                self.assertNotEqual(kwargs["cwd"], self.args.sandbox.resolve().parent)
            if d3d12:
                self.assertEqual(env[runner.D3D12_DEBUG_ENV], "1")
            elif self.args.strict_validation:
                self.assertEqual(env["VK_KHRONOS_VALIDATION_VALIDATE_SYNC"], "true")
                self.assertEqual(env["VK_LOADER_LAYERS_ENABLE"], "VK_LAYER_KHRONOS_validation")
            row_pitch = 256 if d3d12 else 28
            offset_bytes = (512 if d3d12 else 0) if offset is None else offset
            records = [{"type": "device", "build": "test", "backendKind": self.args.backend,
                        "luid": luid}]
            for i in range(2):
                color = "ff0000ff" if i == 0 or stale else "00ffffff"
                row = color * 7
                pad = "00" * (row_pitch - 28)
                records.append({"type": "frame", "index": i, "width": 7, "height": 5, "format": "RGBA8_UNORM",
                                "graphicsTimelineValue": i + 1, "offsetBytes": offset_bytes,
                                "rowPitchBytes": row_pitch,
                                "bytes": "00" * offset_bytes + pad.join([row] * 5)})
            for record in records:
                stdout.write(("ORIGO_CAPTURE " + json.dumps(record) + "\n").encode())
            stdout.write(diagnostics.encode())  # Include diagnostics emitted during native teardown.
            return subprocess.CompletedProcess(command, 0)

        with mock.patch.object(runner.subprocess, "run", side_effect=run):
            return runner.capture(self.args, launch_from_path=launch_from_path)

    def test_path_launch_passes_the_bare_name_and_an_independent_working_directory(self):
        sandbox = self.args.sandbox.resolve()
        with mock.patch.object(runner.shutil, "which", return_value=str(sandbox)) as resolve:
            report = self.capture(SYNC, launch_from_path=True)
        self.assertEqual(report["status"], "passed")
        resolve.assert_called_once()
        self.assertEqual(resolve.call_args.args, (sandbox.name,))
        self.assertEqual(resolve.call_args.kwargs["path"].split(runner.os.pathsep)[0],
                         str(sandbox.parent))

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

    def test_verify_accepts_previous_schema_versions_and_nothing_newer(self):
        self.assertEqual(self.capture(SYNC)["schemaVersion"], 3)
        manifest_path = self.args.output / "manifest.json"
        manifest = json.loads(manifest_path.read_text(encoding="utf-8"))
        for version, accepted in ((1, True), (2, True), (3, True), (4, False)):
            with self.subTest(version=version):
                manifest["schemaVersion"] = version
                manifest_path.write_text(json.dumps(manifest), encoding="utf-8")
                if accepted:
                    self.assertEqual(runner.verify(self.args)["status"], "passed")
                else:
                    with self.assertRaisesRegex(ValueError, "Expected a completed run"):
                        runner.verify(self.args)

    def test_d3d12_strict_capture_checks_both_native_queues_and_allows_only_clear_warning(self):
        self.args.backend = "d3d12"
        self.args.adapter = runner.read_adapter("luid:" + LUID.upper())
        self.assertEqual(self.capture(D3D12)["validation"]["allowedWarnings"], [820])
        self.assertEqual(runner.verify(self.args)["status"], "passed")
        log = self.args.output / "d3d12.log"
        for bad in (D3D12.replace("820", "821"), D3D12.split("ORIGO_D3D12_VALIDATION dxgi")[0]):
            log.write_text(bad, encoding="utf-8")
            with self.assertRaises(ValueError):
                runner.verify(self.args)

    def test_d3d12_capture_requires_the_selected_gpu_and_nonzero_aligned_copy(self):
        self.args.backend = "d3d12"
        self.args.adapter = "luid:" + LUID
        with self.assertRaisesRegex(ValueError, "differs from the requested LUID"):
            self.capture(D3D12, luid="0000000000000000")
        self.args.output = self.root / "wrong-offset"
        with self.assertRaisesRegex(ValueError, "aligned placed footprint"):
            self.capture(D3D12, offset=0)

    def test_unconfirmed_teardown_fails_capture_on_both_backends(self):
        marker = "device teardown: completion unconfirmed (wait: timed out)\n"
        with self.assertRaisesRegex(ValueError, "^sandbox completion: device teardown: completion unconfirmed"):
            self.capture(SYNC + marker)
        self.args.backend = "d3d12"
        self.args.output = self.root / "d3d12"
        with self.assertRaisesRegex(ValueError, "^sandbox completion: device teardown: completion unconfirmed"):
            self.capture(D3D12 + marker)

    def test_pixel_only_capture_needs_no_layer_but_is_not_strict_evidence(self):
        self.args.strict_validation = False
        self.assertEqual(self.capture("")["validation"]["status"], "not-checked")
        self.assertEqual(runner.verify(self.args)["status"], "passed")
        self.args.strict_validation = True
        with self.assertRaisesRegex(ValueError, "Expected a capture with passing"):
            runner.verify(self.args)


class TriangleSmokeTests(unittest.TestCase):
    def test_only_adapter_selection_failure_can_skip(self):
        error = {"operation": "adapter selection",
                 "message": "no adapter meets the offscreen device requirements",
                 "backendCode": None, "frameIndex": None}
        report = {"sandboxExitCode": 1, "backendError": error}
        self.assertTrue(run_triangle_smoke.is_no_adapter(report))
        for details in ({"operation": "create DrawTriangle pipeline"}, {"backendCode": -1},
                        {"frameIndex": 0}, {"message": "unexpected error"}):
            with self.subTest(details=details):
                self.assertFalse(run_triangle_smoke.is_no_adapter(
                    {**report, "backendError": {**error, **details}}))
        self.assertFalse(run_triangle_smoke.is_no_adapter({**report, "sandboxExitCode": 2}))
        self.assertFalse(run_triangle_smoke.is_no_adapter({"sandboxExitCode": 1}))


if __name__ == "__main__":
    unittest.main()
