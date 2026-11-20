"""CPU checks for the window runner's acceptance and failure reporting."""

from contextlib import redirect_stdout
import io
import json
from pathlib import Path
import subprocess
import tempfile
from types import SimpleNamespace
import unittest
from unittest import mock

from apps.sandbox.tests import run_window_checks as runner
from apps.sandbox.tools.vulkan_layers import VALIDATION_LAYER


RECORDED_CLOSE = """\
Swapchain generation 1: 640x360, BGRA8_SRGB, 2 images, FIFO; 0 old generations pending
Acquired window image: acquisition 1, generation 1, image 0
Cancel test after record: retirement fixture queued for reserved timeline 1
cleanup: acquisition 1, generation 1, image 0, graphics timeline 1, present accepted
Retirement fixture released at graphics timeline 1
Window cancellation test passed: 1 cleanup submissions
"""
MINIMIZED_CLOSE = """\
Swapchain generation 1: 640x360, BGRA8_SRGB, 2 images, FIFO; 0 old generations pending
Acquired window image: acquisition 1, generation 1, image 0
Presented red: image 0, graphics timeline 1, generation 1, acquisition 1
Swapchain generation 2: 752x448, BGRA8_SRGB, 2 images, FIFO; 1 old generations pending
Acquired window image: acquisition 2, generation 2, image 0
Presented red: image 0, graphics timeline 2, generation 2, acquisition 2
Released 1 old swapchain generations; 0 pending
Window paused: no drawable area
Window close requested: WM_CLOSE
"""
DEVICE_LOST = """\
Acquired window image: acquisition 1, generation 1, image 0
Fault test: submitted timeline 1; present accepted
Fault test: confirmed timeline 1
Acquired window image: acquisition 2, generation 1, image 1
[simulation] vkQueueSubmit2: window clear at timeline 2, attempt 1; skipped Vulkan call (VkResult -4)
vkQueueSubmit2: window clear for image 1; last submitted timeline 1, last confirmed timeline 1; unresolved acquisition 2 (generation 1, image 1, reserved but not confirmed submitted timeline 2) (VkResult -4)
Fault test stopped as expected; further acquire, submit and cleanup blocked
"""


class WindowChecksTests(unittest.TestCase):
    def test_cancellation_returns_original_image_and_reservation(self):
        evidence = runner.check_cancellation(RECORDED_CLOSE, "record", "close")
        self.assertEqual(evidence["cleanupCount"], 1)
        for before, after, error in (
            ("image 0, graphics timeline", "image 1, graphics timeline", "matching cleanup"),
            ("reserved timeline 1", "reserved timeline 2", "original reservation"),
        ):
            with self.subTest(after=after), self.assertRaisesRegex(ValueError, error):
                runner.check_cancellation(RECORDED_CLOSE.replace(before, after), "record", "close")

    def test_close_minimized_requires_no_dispatch_and_no_pending_generation(self):
        events = [{"event": "open", "clientExtent": [640, 360], "generation": 1},
                  {"event": "resize", "requestedClientExtent": [752, 448],
                   "clientExtent": [752, 448], "generation": 2},
                  {"event": "minimize", "iconic": True, "pausedMilliseconds": 1300},
                  {"event": "close", "iconic": True}]
        result = runner.check_lifecycle(MINIMIZED_CLOSE, events, close_minimized=True)
        self.assertTrue(result["closeAcknowledged"])
        self.assertEqual([frame["graphicsTimelineValue"] for frame in result["frames"]], [1, 2])
        for before, after, error in (
            (runner.PAUSED, runner.PAUSED + "\nAcquired window image: acquisition 3, generation 2, image 1",
             "while paused"),
            ("Released 1 old swapchain generations; 0 pending", "", "not drawn and retired"),
            (runner.CLOSE_REQUEST, "", "WM_CLOSE acknowledgement"),
        ):
            with self.subTest(before=before), self.assertRaisesRegex(ValueError, error):
                runner.check_lifecycle(MINIMIZED_CLOSE.replace(before, after), events, close_minimized=True)

    def test_lifecycle_trace_rejects_even_unsuccessful_acquire_while_minimized(self):
        def create(old, handle, width, height):
            return ("vkCreateSwapchainKHR(...) returns VkResult VK_SUCCESS (0):\n"
                    "    device: VkDevice = D\n    surface: VkSurfaceKHR = F\n"
                    f"    width: uint32_t = {width}\n    height: uint32_t = {height}\n"
                    f"    oldSwapchain: VkSwapchainKHR = {old}\n    pSwapchain: VkSwapchainKHR* = {handle}\n")

        def destroy(handle):
            return f"vkDestroySwapchainKHR(...) returns void:\n    swapchain: VkSwapchainKHR = {handle}\n"

        text = create("0", "A", 640, 360) + MINIMIZED_CLOSE
        text = text.replace("Swapchain generation 2:",
                            create("A", "B", 752, 448) + destroy("A") + "Swapchain generation 2:")
        text += destroy("B")
        result = runner.check_lifecycle_api_dump(text, close_minimized=True)
        self.assertEqual(result["swapchainDestroys"], 2)
        self.assertEqual(result["acquireCallsWhileMinimized"], 0)
        work = "vkAcquireNextImageKHR(...) returns VkResult VK_TIMEOUT (2):\n"
        with self.assertRaisesRegex(ValueError, "vkAcquireNextImageKHR was called while minimized"):
            runner.check_lifecycle_api_dump(text.replace(runner.CLOSE_REQUEST, work + runner.CLOSE_REQUEST),
                                            close_minimized=True)
        with self.assertRaisesRegex(ValueError, "retire its predecessor"):
            runner.check_lifecycle_api_dump(text.replace("oldSwapchain: VkSwapchainKHR = A",
                                                         "oldSwapchain: VkSwapchainKHR = 0"),
                                            close_minimized=True)

    def test_terminal_fault_records_reservation_but_not_a_second_submit(self):
        fault = runner.FAULTS["device-lost"]
        evidence = runner.check_fault(DEVICE_LOST, "device-lost", fault)
        self.assertEqual(evidence["unresolvedAcquisition"]["reservedTimelineValue"], 2)
        self.assertEqual(evidence["lastSubmittedTimelineValue"], 1)
        with self.assertRaisesRegex(ValueError, "submitted or confirmed"):
            runner.check_fault(DEVICE_LOST + "Fault test: confirmed timeline 2\n", "device-lost", fault)
        with self.assertRaisesRegex(ValueError, "Terminal diagnostic"):
            runner.check_fault(DEVICE_LOST.replace("unresolved acquisition 2", "unresolved acquisition 3"),
                               "device-lost", fault)

    def test_shutdown_only_fault_must_follow_successful_presentations(self):
        frames = ("Acquired window image: acquisition 1, generation 1, image 0\n"
                  "Presented red: image 0, graphics timeline 1, generation 1, acquisition 1\n"
                  "Acquired window image: acquisition 2, generation 1, image 1\n"
                  "Presented cyan: image 1, graphics timeline 2, generation 1, acquisition 2\n")
        sim = "[simulation] vkDeviceWaitIdle: window shutdown at timeline 2, attempt 1; skipped Vulkan call (VkResult -4)\n"
        diagnostic = ("vkDeviceWaitIdle: window shutdown: device idle; last submitted timeline 2, "
                      "last confirmed timeline 2; no unresolved acquisition (VkResult -4)\n")
        case = "shutdown-device-lost"
        self.assertEqual(runner.check_shutdown_fault(frames + sim + diagnostic, case)["confirmedTimelineValue"], 2)
        with self.assertRaisesRegex(ValueError, "final drain failure diagnostic"):
            runner.check_shutdown_fault(frames + sim, case)
        with self.assertRaisesRegex(ValueError, "only during final drain"):
            runner.check_shutdown_fault(sim + frames + diagnostic, case)

    def test_sync_requires_layer_and_feature_evidence(self):
        layer = '[Vulkan Loader] INFO | LAYER: Inserted device layer "VK_LAYER_KHRONOS_validation"\n'
        text = layer + "  - Synchronization\n"
        self.assertEqual(runner.check_layers(text, "sync"), [VALIDATION_LAYER])
        with self.assertRaisesRegex(ValueError, "not reported enabled"):
            runner.check_layers(layer, "sync")
        with self.assertRaisesRegex(ValueError, "Expected only"):
            runner.check_layers(text + 'Insert instance layer "VK_LAYER_LUNARG_api_dump"\n', "sync")
        with self.assertRaisesRegex(ValueError, "SYNC-HAZARD"):
            runner.check_layers(text + "SYNC-HAZARD synthetic validation diagnostic\n", "sync")

    def test_timeout_and_unrelated_exit_keep_logs_without_passing(self):
        with tempfile.TemporaryDirectory() as temp:
            root = Path(temp)
            sandbox = root / "sandbox.exe"
            sandbox.write_bytes(b"sandbox fixture")
            args = SimpleNamespace(sandbox=sandbox, output=root / "run", adapter=None, timeout=1,
                                   api_dump=False, case=["device-lost", "wait-exhausted"])

            def run(command, *, stdout, timeout, **kwargs):
                stdout.write(b"partial sandbox log\n")
                if command[-1] == "device-lost":
                    raise subprocess.TimeoutExpired(command, timeout)
                return subprocess.CompletedProcess(command, 1)

            with mock.patch.object(runner.subprocess, "run", side_effect=run), redirect_stdout(io.StringIO()):
                self.assertEqual(runner.run_checks(args), 1)
            report = json.loads((args.output / "manifest.json").read_text(encoding="utf-8"))
            self.assertEqual(report["status"], "failed")
            timed_out, unrelated = report["runs"]
            self.assertIsNone(timed_out["sandboxExitCode"])
            self.assertIn("timed out", timed_out["error"])
            self.assertEqual(unrelated["sandboxExitCode"], unrelated["expectedSandboxExitCode"])
            self.assertEqual(unrelated["status"], "failed")
            for case in report["runs"]:
                self.assertEqual((args.output / case["log"]).read_bytes(), b"partial sandbox log\n")


if __name__ == "__main__":
    unittest.main()
