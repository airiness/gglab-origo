"""Offline checks for readback publication, validation evidence and archived recipes."""

from contextlib import redirect_stderr, redirect_stdout
import io
import json
from pathlib import Path
import subprocess
import tempfile
import unittest
from unittest import mock

from src.rhi.tests import offscreen_recipe as recipe
from src.rhi.tests import run_clear_recipe as runner


SYNC = ('[Vulkan Loader] INFO | LAYER: Inserted device layer "VK_LAYER_KHRONOS_validation"\n'
        '  - Synchronization\n')
DEBUG = ("ORIGO_D3D12_VALIDATION probe checked 0\n"
         "ORIGO_D3D12_VALIDATION device allowed warning 820 no optimized clear value\n"
         "ORIGO_D3D12_VALIDATION device checked 1\n"
         "ORIGO_D3D12_VALIDATION dxgi checked 0\n")
UUID = "0a000000-0000-0000-0000-000000000001"
LUID = "89ea000000000000"
CLEAR = recipe.RECIPES / "red-cyan.json"
TRIANGLE = recipe.RECIPES / "draw-triangle.json"
STALE = "cyan mismatch at (0, 0): expected [0, 255, 255, 255], got [255, 0, 0, 255]"


def records(backend="vulkan", *, offset=0, pitch=28, stale=False):
    uuid = UUID if backend == "vulkan" else "-"
    lines = [f"device {backend} Develop {uuid} {LUID} Test GPU", "runtime version 1", "detail queue 0"]
    for i, color in enumerate(("ff0000ff", "ff0000ff" if stale else "00ffffff")):
        data = "cc" * offset + ("ee" * (pitch - 28)).join([color * 7] * 5)
        lines.append(f"frame {i} {i + 1} 7 5 RGBA8_UNORM {offset} {pitch} {data}")
    return "".join("ORIGO_READBACK " + line + "\n" for line in lines)


class RecipeTests(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.root = Path(temp.name)
        self.exe = self.root / "readback test"
        self.exe.write_bytes(b"executable")
        self.run_dir = self.root / "output"
        self.manifest = self.run_dir / "manifest.json"

    def launch(self, text, *extra, backend="vulkan", code=0, expected=0, ctest=False):
        args = ["--exe", str(self.exe), "--backend", backend, *extra]
        args.extend(["--ctest"] if ctest else ["--output", str(self.run_dir)])

        def run(command, *, env, stdout, **kwargs):
            self.assertEqual(command[:12], [str(self.exe), "--backend", backend, "--capture-clears",
                                            "1", "0", "0", "1", "0", "1", "1", "1"])
            if "--strict-validation" in extra:
                if backend == "vulkan":
                    self.assertEqual(env["VK_KHRONOS_VALIDATION_VALIDATE_SYNC"], "true")
                else:
                    self.assertEqual(env["ORIGO_D3D12_DEBUG_LAYER"], "1")
            stdout.write(text.encode())
            return subprocess.CompletedProcess(command, code)

        output = io.StringIO()
        with mock.patch.object(subprocess, "run", side_effect=run), \
                redirect_stdout(output), redirect_stderr(output):
            status = runner.main(args)
        self.assertEqual(status, expected, output.getvalue())
        return output.getvalue()

    def report(self):
        return json.loads(self.manifest.read_bytes())

    def publish(self, report):
        self.manifest.write_text(json.dumps(report), encoding="utf-8")

    def test_rows_preserve_offset_pitch_and_channel_order(self):
        rows = [bytes(range(start, start + 28)) for start in range(0, 140, 28)]
        path = self.root / "pattern.npy"
        data = b"skip" + b"pad!".join(rows)
        recipe.write_pixels(path, data, 4, 32)
        self.assertEqual(recipe.read_pixels(path), b"".join(rows))
        with self.assertRaisesRegex(ValueError, "exceed"):
            recipe.write_pixels(self.root / "short.npy", data[:-1], 4, 32)

    def test_actual_offset_pitch_and_requested_alignment(self):
        self.launch(records("d3d12", offset=512, pitch=256) + DEBUG, "--adapter", "luid:" + LUID,
                    "--strict-validation", "--row-alignment", "256", backend="d3d12")
        report = recipe.verify(self.run_dir, CLEAR, strict=True)
        self.assertEqual(report["validation"]["allowedWarnings"], [820])
        self.assertEqual(recipe.read_pixels(self.run_dir / "cyan.npy"), bytes.fromhex("00ffffff") * 35)
        for offset, pitch in ((0, 256), (1, 256), (512, 28)):
            with self.assertRaisesRegex(ValueError, "placed footprint"):
                recipe.check_layout("d3d12", offset, pitch)
        self.run_dir = self.root / "wrong alignment"
        self.assertIn("row pitch", self.launch(records(), "--row-alignment", "256", expected=1))

    def test_ordinary_capture_cannot_supply_strict_evidence_or_overwrite_a_run(self):
        self.launch(records())
        recipe.verify(self.run_dir, CLEAR)
        with self.assertRaisesRegex(ValueError, "passing sync"):
            recipe.verify(self.run_dir, CLEAR, strict=True)
        original = self.manifest.read_bytes()
        self.launch(records(stale=True), expected=1)
        self.assertEqual(self.manifest.read_bytes(), original)

    def test_legacy_vulkan_schemas_without_backend_or_execution_path(self):
        self.launch(records() + SYNC, "--strict-validation", "--adapter", UUID)
        report = self.report()
        report["sandboxExitCode"] = report.pop("readbackExitCode")
        del report["executionPath"], report["device"]["executionPath"], report["device"]["backendKind"]
        for version in (1, 2):
            report["schemaVersion"] = version
            self.publish(report)
            recipe.verify(self.run_dir, CLEAR, strict=True)
        early = self.root / "step0-red-cyan.json"
        early.write_bytes(CLEAR.read_bytes().replace(b"offscreen-clear/v1", b"step0-clear/v1"))
        report["schemaVersion"] = 1
        report["recipe"] = {"fixture": "step0-clear/v1", "version": 1,
                            "sha256": "578e0372cdee9e17b14840cc16bed13ac5e8675d1a4a45b6c0674a4852a94f11"}
        self.publish(report)
        recipe.verify(self.run_dir, early, strict=True)

    def test_manifest_identity_order_completion_and_exit(self):
        self.launch(records())
        original = self.manifest.read_bytes()
        for key, value, message in (
                ("schemaVersion", 4, "version"), ("schemaVersion", True, "version"),
                ("status", "running", "completed"), ("recipe.sha256", "0" * 64, "SHA-256"),
                ("executionPath", "graph", "execution path"), ("frames", [], "frame count"),
                ("frames.1.id", "red", "order"), ("frames.0.artifact", "../red.npy", "artifact path"),
                ("frames.1.completion.queue", "copy", "graphics"), ("frames.1.completion.value", 1, "point"),
                ("frames.0.completion.value", True, "point"), ("frames.0.rowPitchBytes", 27, "pitch"),
                ("frames.0.comparison.matched", 34, "comparison"), ("loader.log", "../loader.log", "log path"),
                ("readbackExitCode", 77, "process"), ("requestedAdapter", "luid:" + "0" * 16, "LUID")):
            with self.subTest(key=key):
                report = json.loads(original)
                *parents, field = key.split(".")
                target = report
                for parent in parents:
                    target = target[int(parent) if parent.isdigit() else parent]
                target[field] = value
                self.publish(report)
                with self.assertRaisesRegex(ValueError, message):
                    recipe.verify(self.run_dir, CLEAR)

    def test_npy_type_shape_order_size_and_stale_frame(self):
        self.launch(records())
        cyan = self.run_dir / "cyan.npy"
        data = cyan.read_bytes()
        for corrupt in (data.replace(b"|u1", b"|i1"), data.replace(b"5, 7, 4", b"7, 5, 4"),
                        data.replace(b"False", b"True "), data[:-1], data + b"x"):
            cyan.write_bytes(corrupt)
            with self.assertRaisesRegex(ValueError, "cyan.npy"):
                recipe.verify(self.run_dir, CLEAR)
        cyan.write_bytes((self.run_dir / "red.npy").read_bytes())
        with self.assertRaises(ValueError) as error:
            recipe.verify(self.run_dir, CLEAR)
        self.assertEqual(str(error.exception), STALE)

    def test_triangle_manual_graph_and_green_tolerance(self):
        self.launch(records())
        report = self.report()
        _, report["recipe"] = recipe.read_recipe(TRIANGLE)
        frame = report["frames"][0]
        frame.update(id="triangle", clear=[0, 0, 0, 1], artifact="triangle.npy")
        frame["comparison"].update(expectedRGBA8=[0, 128, 255, 255], toleranceRGBA8=[0, 1, 0, 0])
        report["frames"] = [frame]
        path = self.run_dir / "triangle.npy"
        recipe.write_pixels(path, bytes([0, 127, 255, 255]) * 35, 0, 28)
        self.publish(report)
        recipe.verify(self.run_dir, TRIANGLE, execution="manual")
        report["executionPath"] = report["device"]["executionPath"] = "graph"
        self.publish(report)
        with self.assertRaisesRegex(ValueError, "execution plan"):
            recipe.verify(self.run_dir, TRIANGLE)
        frame["graphDump"] = "DrawTriangle"
        self.publish(report)
        recipe.verify(self.run_dir, TRIANGLE, execution="graph")
        with self.assertRaisesRegex(ValueError, "execution path"):
            recipe.verify(self.run_dir, TRIANGLE, execution="manual")
        path.write_bytes(path.read_bytes()[:-4] + bytes([0, 126, 255, 255]))
        with self.assertRaisesRegex(ValueError, r"triangle mismatch at \(6, 4\)"):
            recipe.verify(self.run_dir, TRIANGLE)

    def test_dirty_sync_log_or_missing_layer_fails_even_with_correct_pixels(self):
        self.assertIn("not reported enabled", self.launch(
            records() + SYNC.splitlines()[0], "--strict-validation", expected=1))
        report = self.report()
        self.assertEqual([f["comparison"]["matched"] for f in report["frames"]], [35, 35])
        self.assertEqual((report["status"], report["validation"]["status"]), ("failed", "failed"))
        for text in (SYNC.splitlines()[1], SYNC + "VUID-test", SYNC + "SYNC-HAZARD test"):
            self.assertEqual(recipe.validation_evidence("vulkan", text)["status"], "failed")

    def test_bad_pixels_do_not_hide_valid_layer_evidence(self):
        self.assertIn(STALE, self.launch(records(stale=True) + SYNC, "--strict-validation", expected=1))
        report = self.report()
        self.assertEqual(report["stage"], "cyan: compare")
        self.assertEqual(report["validation"]["status"], "passed")
        self.assertEqual(report["frames"][1]["comparison"]["firstMismatch"]["actualRGBA8"], [255, 0, 0, 255])

    def test_khronos_feature_status_requires_active_layer_and_explicit_enable(self):
        status = ("vkCreateInstance(): Khronos Validation Layer Active:\n"
                  "    Current Enables: VK_VALIDATION_FEATURE_ENABLE_SYNCHRONIZATION_VALIDATION_EXT.\n")
        text = status + SYNC.splitlines()[0] + "\n"
        self.launch(records() + text, "--strict-validation")
        recipe.verify(self.run_dir, CLEAR, strict=True)
        for valid in (text, SYNC):
            self.assertEqual(recipe.validation_evidence("vulkan", valid.replace("\n", "\r\n"))["status"], "passed")
        for invalid in (status, text.replace("Enables", "Disables"), text.replace("Active", "Requested"),
                        text.replace("SYNCHRONIZATION_VALIDATION", "GPU_ASSISTED"), text + "SYNC-HAZARD test"):
            self.assertEqual(recipe.validation_evidence("vulkan", invalid)["status"], "failed")

    def test_strict_verify_rechecks_each_queue_and_warning(self):
        self.launch(records("d3d12", offset=512, pitch=256) + DEBUG, "--strict-validation", backend="d3d12")
        log = self.run_dir / "d3d12.log"
        for line in DEBUG.splitlines():
            log.write_text(DEBUG.replace(line, ""), encoding="utf-8")
            with self.assertRaises(ValueError):
                recipe.verify(self.run_dir, CLEAR)
        log.write_text(DEBUG.replace("820", "821"), encoding="utf-8")
        with self.assertRaisesRegex(ValueError, "821"):
            recipe.verify(self.run_dir, CLEAR)

    def test_verify_rechecks_sync_and_teardown(self):
        self.launch(records() + SYNC, "--strict-validation")
        for marker in ("Validation Warning: injected", "device teardown: completion unconfirmed"):
            (self.run_dir / "loader.log").write_text(SYNC + marker, encoding="utf-8")
            with self.assertRaisesRegex(ValueError, marker):
                recipe.verify(self.run_dir, CLEAR)

    def test_only_ctest_auto_without_a_device_can_skip(self):
        empty = "ORIGO_READBACK no-adapter\n"
        self.launch(empty, code=77, ctest=True, expected=77)
        self.launch(empty, code=77, expected=1)
        self.launch(empty, "--adapter", UUID, code=77, ctest=True, expected=1)
        for code, text in ((1, empty), (77, ""), (77, empty + "completion unconfirmed\n"),
                           (77, records()), (-1, records()), (0, records() + "completion unconfirmed\n")):
            self.launch(text, code=code, ctest=True, expected=1)

    def test_mismatched_device_and_malformed_records_fail_capture(self):
        self.assertIn("LUID", self.launch(records(), "--adapter", "luid:" + "0" * 16, ctest=True, expected=1))
        self.assertIn("backend", self.launch(records("d3d12"), ctest=True, expected=1))
        for text in (records().replace("frame 1", "frame 0"), records().replace("7 5", "5 7"),
                     records().replace("frame 1 2", "frame 1 1"), records().split("ORIGO_READBACK frame 1")[0]):
            self.launch(text, ctest=True, expected=1)
