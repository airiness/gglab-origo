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


BASE_WSI = "base WSI (reacquire proof; device idle at shutdown)"
PRESENT_FENCES = "VK_EXT_swapchain_maintenance1 present fences"
RECORDED_CLOSE = """\
Swapchain generation 1: 640x360, BGRA8_SRGB, 2 images, FIFO
Acquired window image: acquisition 1, generation 1, image 0
Cancel test after record: returning the image with the recorded list
cleanup: acquisition 1, generation 1, image 0, graphics timeline 1, present accepted
Window cancellation test passed: 1 cleanup submissions
Released swapchain generation 1: shutdown
"""
MINIMIZED_CLOSE = """\
Swapchain generation 1: 640x360, BGRA8_SRGB, 2 images, FIFO
Acquired window image: acquisition 1, generation 1, image 0
Presented red: image 0, graphics timeline 1, generation 1, acquisition 1
Swapchain generation 2: 752x448, BGRA8_SRGB, 2 images, FIFO
Acquired window image: acquisition 2, generation 2, image 0
Presented red: image 0, graphics timeline 2, generation 2, acquisition 2
Released swapchain generation 1: reacquire proof
Acquired window image: acquisition 3, generation 2, image 1
Presented red: image 1, graphics timeline 3, generation 2, acquisition 3
Window paused: no drawable area
Window close requested: WM_CLOSE
Released swapchain generation 2: shutdown
"""
DEVICE_LOST = """\
Acquired window image: acquisition 1, generation 1, image 0
Presented red: image 0, graphics timeline 1, generation 1, acquisition 1
Fault test: submitted timeline 1; present accepted
Fault test: confirmed timeline 1
Acquired window image: acquisition 2, generation 1, image 1
[simulation] vkQueueSubmit2: swapchain frame at timeline 2, call 2; skipped Vulkan call (VkResult -4)
vkQueueSubmit2: swapchain frame (VkResult -4)
Fault test stopped: the device fault blocks further acquire and begin
Released swapchain generation 1: shutdown
vkQueueSubmit2: swapchain frame; last submitted timeline 1, last confirmed timeline 1; unreturned acquisition 2 (generation 1, image 1, acquired) (VkResult -4)
vkQueueSubmit2: swapchain frame; last submitted timeline 1, last confirmed timeline 1 (VkResult -4)
"""
REBUILD_CHAIN = """\
Swapchain generation 1: 640x360, BGRA8_SRGB, 2 images, FIFO
Acquired window image: acquisition 1, generation 1, image 0
Presented red: image 0, graphics timeline 1, generation 1, acquisition 1
Swapchain generation 2: 640x360, BGRA8_SRGB, 2 images, FIFO
Acquired window image: acquisition 2, generation 2, image 0
Presented red: image 0, graphics timeline 2, generation 2, acquisition 2
Swapchain generation 3: 640x360, BGRA8_SRGB, 2 images, FIFO
Rebuild chain test: generations 1 and 2 presented once before rebuilding to generation 3
Acquired window image: acquisition 3, generation 3, image 0
Presented red: image 0, graphics timeline 3, generation 3, acquisition 3
Acquired window image: acquisition 4, generation 3, image 1
Presented red: image 1, graphics timeline 4, generation 3, acquisition 4
Released swapchain generation 1: reacquire proof
Released swapchain generation 2: reacquire proof
Acquired window image: acquisition 5, generation 3, image 0
Presented cyan: image 0, graphics timeline 5, generation 3, acquisition 5
Released swapchain generation 3: shutdown
"""


class WindowChecksTests(unittest.TestCase):
    def test_cancellation_returns_original_image_on_the_requested_path(self):
        evidence = runner.check_cancellation(RECORDED_CLOSE, "record", "close", BASE_WSI)
        self.assertEqual(evidence["cleanupCount"], 1)
        self.assertEqual(evidence["generationReleases"], [{"generation": 1, "release": "shutdown"}])
        for before, after, error in (
            ("image 0, graphics timeline", "image 1, graphics timeline", "matching cleanup"),
            ("after record: returning the image with the recorded list",
             "after acquire: no command list recorded", "requested return path"),
            ("generation 1: shutdown", "generation 1: present fences", "released by present fences"),
            ("Released swapchain generation 1: shutdown\n", "", "released exactly once"),
        ):
            with self.subTest(after=after), self.assertRaisesRegex(ValueError, error):
                runner.check_cancellation(RECORDED_CLOSE.replace(before, after), "record", "close", BASE_WSI)

    def test_close_minimized_requires_no_dispatch_and_no_pending_generation(self):
        events = [{"event": "open", "clientExtent": [640, 360], "generation": 1},
                  {"event": "resize", "requestedClientExtent": [752, 448],
                   "clientExtent": [752, 448], "generation": 2},
                  {"event": "minimize", "iconic": True, "pausedMilliseconds": 1300},
                  {"event": "close", "iconic": True}]
        result = runner.check_lifecycle(MINIMIZED_CLOSE, events, True, BASE_WSI)
        self.assertTrue(result["closeAcknowledged"])
        self.assertEqual([frame["graphicsTimelineValue"] for frame in result["frames"]], [1, 2, 3])
        self.assertEqual([release["release"] for release in result["generationReleases"]],
                         ["reacquire proof", "shutdown"])
        for before, after, error in (
            (runner.PAUSED, runner.PAUSED + "\nAcquired window image: acquisition 4, generation 2, image 0",
             "while paused"),
            ("Released swapchain generation 1: reacquire proof\n", "", "not drawn and retired"),
            ("generation 1: reacquire proof", "generation 1: present fences", "released by present fences"),
            (runner.CLOSE_REQUEST, "", "WM_CLOSE acknowledgement"),
        ):
            with self.subTest(before=before), self.assertRaisesRegex(ValueError, error):
                runner.check_lifecycle(MINIMIZED_CLOSE.replace(before, after), events, True, BASE_WSI)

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

    def test_device_fault_reports_the_unreturned_image_at_shutdown(self):
        fault = runner.FAULTS["device-lost"]
        evidence = runner.check_fault(DEVICE_LOST, "device-lost", fault)
        self.assertEqual(evidence["unreturnedAcquisition"]["acquisition"], 2)
        self.assertEqual(evidence["lastSubmittedTimelineValue"], 1)
        self.assertEqual(evidence["simulations"][0]["call"], 2)
        with self.assertRaisesRegex(ValueError, "submitted or confirmed"):
            runner.check_fault(DEVICE_LOST + "Fault test: confirmed timeline 2\n", "device-lost", fault)
        with self.assertRaisesRegex(ValueError, "Shutdown diagnostic"):
            runner.check_fault(DEVICE_LOST.replace("unreturned acquisition 2", "unreturned acquisition 3"),
                               "device-lost", fault)
        with self.assertRaisesRegex(ValueError, "call number"):
            runner.check_fault(DEVICE_LOST.replace("call 2;", "call 1;"), "device-lost", fault)

    def test_shutdown_only_fault_must_follow_successful_presentations(self):
        frames = ("Acquired window image: acquisition 1, generation 1, image 0\n"
                  "Presented red: image 0, graphics timeline 1, generation 1, acquisition 1\n"
                  "Acquired window image: acquisition 2, generation 1, image 1\n"
                  "Presented cyan: image 1, graphics timeline 2, generation 1, acquisition 2\n")
        sim = ("[simulation] vkDeviceWaitIdle: swapchain shutdown at timeline 2, call 1; "
               "skipped Vulkan call (VkResult -4)\n")
        diagnostic = ("vkDeviceWaitIdle: swapchain shutdown: device idle; last submitted timeline 2, "
                      "last confirmed timeline 2; no unreturned image (VkResult -4)\n")
        case = "shutdown-device-lost"
        self.assertEqual(runner.check_shutdown_fault(frames + sim + diagnostic, case)["confirmedTimelineValue"], 2)
        with self.assertRaisesRegex(ValueError, "final drain failure diagnostic"):
            runner.check_shutdown_fault(frames + sim, case)
        with self.assertRaisesRegex(ValueError, "only during the swapchain's final drain"):
            runner.check_shutdown_fault(sim + frames + diagnostic, case)

        timeout = ("[simulation] vkWaitSemaphores: swapchain shutdown at timeline 2, call 1; "
                   "skipped Vulkan call (VkResult 2)\n"
                   "vkWaitSemaphores: swapchain shutdown: graphics timeline; last submitted timeline 2, "
                   "last confirmed timeline 1; no unreturned image (VkResult 2)\n")
        self.assertEqual(runner.check_shutdown_fault(frames + timeout, "shutdown-wait-timeout")
                         ["confirmedTimelineValue"], 1)
        with self.assertRaisesRegex(ValueError, "unexpected confirmed point"):
            runner.check_shutdown_fault(frames + timeout.replace("confirmed timeline 1", "confirmed timeline 2"),
                                        "shutdown-wait-timeout")

    def test_rebuild_chain_releases_both_old_generations_from_the_third(self):
        evidence = runner.check_rebuild_chain(REBUILD_CHAIN, "fifo", BASE_WSI)
        self.assertEqual([release["release"] for release in evidence["generationReleases"]],
                         ["reacquire proof", "reacquire proof", "shutdown"])
        fenced = REBUILD_CHAIN.replace("reacquire proof", "present fences")
        self.assertFalse(runner.check_rebuild_chain(fenced, "fifo", PRESENT_FENCES)["mailboxRejected"])
        for text, retirement, error in (
            (REBUILD_CHAIN.replace("generation 1: reacquire proof", "generation 1: shutdown"), BASE_WSI,
             "by reacquire proof"),
            (REBUILD_CHAIN, PRESENT_FENCES, "by their present fences"),
            (REBUILD_CHAIN.replace("Presented red: image 0, graphics timeline 2",
                                   "Present out of date (red): image 0, graphics timeline 2"), BASE_WSI,
             "Generation 2 was not presented exactly once"),
        ):
            with self.subTest(error=error), self.assertRaisesRegex(ValueError, error):
                runner.check_rebuild_chain(text, "fifo", retirement)

        self.assertTrue(runner.check_rebuild_chain(runner.MAILBOX_NEEDS_PRESENT_FENCES + "\n", "mailbox", BASE_WSI)
                        ["mailboxRejected"])
        with self.assertRaisesRegex(ValueError, "was not rejected"):
            runner.check_rebuild_chain(REBUILD_CHAIN, "mailbox", BASE_WSI)
        with self.assertRaisesRegex(ValueError, "requested present mode"):
            runner.check_rebuild_chain(fenced, "mailbox", PRESENT_FENCES)

    def test_mailbox_rejection_with_present_fences_requires_missing_surface_mode(self):
        unsupported = runner.MAILBOX_SURFACE_UNSUPPORTED + "\n"
        self.assertEqual(runner.expected_mailbox_rejection(unsupported, PRESENT_FENCES),
                         runner.MAILBOX_SURFACE_UNSUPPORTED)
        self.assertTrue(runner.check_rebuild_chain(unsupported, "mailbox", PRESENT_FENCES)
                        ["mailboxRejected"])
        self.assertIsNone(runner.expected_mailbox_rejection("create swapchain: device lost\n",
                                                           PRESENT_FENCES))
        with self.assertRaisesRegex(ValueError, "was not rejected at swapchain creation"):
            runner.check_rebuild_chain(REBUILD_CHAIN + unsupported, "mailbox", PRESENT_FENCES)

    def test_command_pools_stay_within_the_frame_slot_bound(self):
        pool = ("vkCreateCommandPool(device, pCreateInfo, pAllocator, pCommandPool) returns VkResult VK_SUCCESS (0):\n"
                "    device: VkDevice = D\n")
        self.assertEqual(runner.check_api_dump(pool * runner.MAX_COMMAND_POOLS, [], None)["commandPools"],
                         runner.MAX_COMMAND_POOLS)
        with self.assertRaisesRegex(ValueError, "command pools"):
            runner.check_api_dump(pool * (runner.MAX_COMMAND_POOLS + 1), [], None)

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
