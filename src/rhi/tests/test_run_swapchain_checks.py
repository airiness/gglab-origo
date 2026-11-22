"""CPU checks for the RHI scenario verdicts and failure reporting."""

from contextlib import redirect_stdout
import io
import json
from pathlib import Path
import subprocess
import tempfile
from types import SimpleNamespace
import unittest
from unittest import mock

from src.rhi.tests import run_swapchain_checks as runner


BASE_WSI = "base WSI (reacquire proof; device idle at shutdown)"
PRESENT_FENCES = "VK_EXT_swapchain_maintenance1 present fences"
RECORDED_CLOSE = """\
Swapchain generation 1: 640x360, BGRA8_SRGB, 2 images, FIFO
Acquired window image: acquisition 1, generation 1, image 0
Incomplete submissions rejected; completing the same list and image
Cancel test after record: returning the image with the recorded list
cleanup: acquisition 1, generation 1, image 0, graphics timeline 1, present accepted
Window cancellation test passed: 1 cleanup submissions
Released swapchain generation 1: shutdown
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
GENERATION_1 = "Swapchain generation 1: 640x360, BGRA8_SRGB, 2 images, FIFO\n"
EXECUTION_UNKNOWN = GENERATION_1 + """\
Acquired window image: acquisition 1, generation 1, image 0
Presented red: image 0, graphics timeline 1, generation 1, acquisition 1
Fault test: submitted timeline 1; present accepted
Fault test: confirmed timeline 1
Acquired window image: acquisition 2, generation 1, image 1
[simulation] vkQueueSubmit2: swapchain frame at timeline 2, call 2; skipped Vulkan call (VkResult -13)
vkQueueSubmit2: swapchain frame (VkResult -13)
Fault test stopped: the device fault blocks further acquire and begin
vkQueueSubmit2: swapchain frame; last submitted timeline 1, last confirmed timeline 1; unreturned acquisition 2 (generation 1, image 1, acquired) (VkResult -13)
Retained Vulkan device until process exit
vkQueueSubmit2: swapchain frame; last submitted timeline 1, last confirmed timeline 1 (VkResult -13)
Retained Vulkan surface until process exit
Retained Vulkan instance until process exit
"""
REBUILD_COLLECT_ERROR = GENERATION_1 + """\
Acquired window image: acquisition 1, generation 1, image 0
Presented red: image 0, graphics timeline 1, generation 1, acquisition 1
[simulation] vkWaitForFences: swapchain rebuild collection at timeline 1, call 1; skipped Vulkan call (VkResult -1)
vkWaitForFences: swapchain rebuild collection (VkResult -1)
Swapchain generation 2: 640x360, BGRA8_SRGB, 2 images, FIFO
Released swapchain generation 1: present fences
Acquired window image: acquisition 2, generation 2, image 0
Presented red: image 0, graphics timeline 2, generation 2, acquisition 2
Acquired window image: acquisition 3, generation 2, image 1
Presented cyan: image 1, graphics timeline 3, generation 2, acquisition 3
Rebuild collection test: generation 2 stayed usable after the failed collection
Released swapchain generation 2: shutdown
"""
REBUILD_DEVICE_LOST = GENERATION_1 + """\
Acquired window image: acquisition 1, generation 1, image 0
Presented red: image 0, graphics timeline 1, generation 1, acquisition 1
[simulation] vkWaitForFences: swapchain rebuild collection at timeline 1, call 1; skipped Vulkan call (VkResult -4)
vkWaitForFences: swapchain rebuild collection (VkResult -4)
Swapchain generation 2: 640x360, BGRA8_SRGB, 2 images, FIFO
Fault test stopped: the device fault blocks further acquire and begin
Released swapchain generation 1: shutdown
Released swapchain generation 2: shutdown
vkWaitForFences: swapchain rebuild collection; last submitted timeline 1, last confirmed timeline 1; no unreturned image (VkResult -4)
"""


class SwapchainChecksTests(unittest.TestCase):
    def test_ctest_requires_the_expected_fault_evidence(self):
        identity = (
            "Selected adapter: Test GPU (00000000-0000-0000-0000-000000000001)\n"
            "Build configuration: Develop\nVulkan API: 1.4.0\nDriver version (raw): 1\n"
            "Graphics/present queue family: 0\n"
            f"Swapchain retirement: {BASE_WSI}\n"
            "Swapchain generation 1: 640x360, BGRA8_SRGB, 2 images, FIFO\n"
        )
        args = SimpleNamespace(test_program=Path("test.exe"), ctest_case="device-lost",
                               adapter=None, timeout=1)
        with mock.patch.object(runner.subprocess, "run") as run, redirect_stdout(io.StringIO()):
            run.return_value = subprocess.CompletedProcess([], 1, (identity + DEVICE_LOST).encode())
            self.assertEqual(runner.run_ctest_case(args), 0)
            run.return_value = subprocess.CompletedProcess([], 1, identity.encode())
            with self.assertRaisesRegex(ValueError, "Acquisition identifiers are missing"):
                runner.run_ctest_case(args)

    def test_cancellation_returns_original_image_on_the_requested_path(self):
        evidence = runner.check_cancellation(RECORDED_CLOSE, "record", "close", BASE_WSI)
        self.assertEqual(evidence["cleanupCount"], 1)
        self.assertEqual(evidence["generationReleases"], [{"generation": 1, "release": "shutdown"}])
        with self.assertRaisesRegex(ValueError, "rejected list and image"):
            runner.check_cancellation(RECORDED_CLOSE.replace(runner.INCOMPLETE_REJECTED + "\n", ""),
                                      "record", "close", BASE_WSI)
        for before, after, error in (
            ("image 0, graphics timeline", "image 1, graphics timeline", "matching cleanup"),
            ("after record: returning the image with the recorded list",
             "after acquire: no command list recorded", "requested return path"),
            ("generation 1: shutdown", "generation 1: present fences", "released by present fences"),
            ("Released swapchain generation 1: shutdown\n", "", "released exactly once"),
        ):
            with self.subTest(after=after), self.assertRaisesRegex(ValueError, error):
                runner.check_cancellation(RECORDED_CLOSE.replace(before, after), "record", "close", BASE_WSI)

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

    def test_unknown_execution_keeps_native_objects_until_exit(self):
        evidence = runner.check_case(EXECUTION_UNKNOWN, "execution-unknown", 1, BASE_WSI)
        self.assertEqual(evidence["retainedUntilExit"], ["device", "instance", "surface"])
        self.assertEqual(evidence["generationReleases"], [])
        for text, case, error in (
            (EXECUTION_UNKNOWN.replace("Retained Vulkan surface until process exit\n", ""), "execution-unknown",
             "Teardown retained"),
            (EXECUTION_UNKNOWN + "Released swapchain generation 1: shutdown\n", "execution-unknown",
             "released although"),
            (GENERATION_1 + DEVICE_LOST + "Retained Vulkan device until process exit\n", "device-lost",
             "Teardown retained"),
        ):
            with self.subTest(error=error), self.assertRaisesRegex(ValueError, error):
                runner.check_case(text, case, 1, BASE_WSI)

    def test_failed_rebuild_collection_keeps_the_new_generation(self):
        evidence = runner.check_case(REBUILD_COLLECT_ERROR, "rebuild-collect-error", 0, PRESENT_FENCES)
        self.assertEqual([release["release"] for release in evidence["generationReleases"]],
                         ["present fences", "shutdown"])
        late = REBUILD_COLLECT_ERROR.replace("Released swapchain generation 1: present fences\n", "").replace(
            "Released swapchain generation 2: shutdown\n",
            "Released swapchain generation 2: shutdown\nReleased swapchain generation 1: present fences\n")
        swapped = REBUILD_COLLECT_ERROR.replace("Presented red: image 0, graphics timeline 2",
                                                "Presented cyan: image 0, graphics timeline 2")
        for text, error in ((late, "Old generation 1 was not released"),
                            (swapped, "red then cyan after the failed collection"),
                            (REBUILD_COLLECT_ERROR.replace("call 1;", "call 2;"), "one simulated collection")):
            with self.subTest(error=error), self.assertRaisesRegex(ValueError, error):
                runner.check_case(text, "rebuild-collect-error", 0, PRESENT_FENCES)

        lost = runner.check_case(REBUILD_DEVICE_LOST, "rebuild-device-lost", 1, BASE_WSI)
        self.assertIn("no unreturned image", lost["shutdownDiagnostic"])
        with self.assertRaisesRegex(ValueError, "Expected test exit 1"):
            runner.check_case(REBUILD_DEVICE_LOST, "rebuild-device-lost", 0, BASE_WSI)
        with self.assertRaisesRegex(ValueError, "block further acquire"):
            runner.check_case(REBUILD_DEVICE_LOST.replace(runner.DEVICE_FAULT_STOP + "\n", ""),
                              "rebuild-device-lost", 1, BASE_WSI)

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

    def test_timeout_and_unrelated_exit_keep_logs_without_passing(self):
        with tempfile.TemporaryDirectory() as temp:
            root = Path(temp)
            sandbox = root / "sandbox.exe"
            sandbox.write_bytes(b"sandbox fixture")
            args = SimpleNamespace(test_program=sandbox, output=root / "run", adapter=None, timeout=1,
                                   api_dump=False, case=["device-lost", "wait-exhausted"])

            def run(command, *, stdout, timeout, **kwargs):
                if command[-1] == "--list-cases":
                    return subprocess.CompletedProcess(command, 0, "\n".join(runner.CASES).encode())
                stdout.write(b"partial sandbox log\n")
                if command[-1] == "device-lost":
                    raise subprocess.TimeoutExpired(command, timeout)
                return subprocess.CompletedProcess(command, 1)

            with mock.patch.object(runner.subprocess, "run", side_effect=run), redirect_stdout(io.StringIO()):
                self.assertEqual(runner.run_checks(args), 1)
            report = json.loads((args.output / "manifest.json").read_text(encoding="utf-8"))
            self.assertEqual(report["status"], "failed")
            timed_out, unrelated = report["runs"]
            self.assertIsNone(timed_out["testExitCode"])
            self.assertIn("timed out", timed_out["error"])
            self.assertEqual(unrelated["testExitCode"], unrelated["expectedTestExitCode"])
            self.assertEqual(unrelated["status"], "failed")
            for case in report["runs"]:
                self.assertEqual((args.output / case["log"]).read_bytes(), b"partial sandbox log\n")

    def test_default_cases_follow_the_test_program_list(self):
        with tempfile.TemporaryDirectory() as temp:
            root = Path(temp)
            sandbox = root / "sandbox.exe"
            sandbox.write_bytes(b"sandbox fixture")
            listed = [b"cancel-acquire-close\nforeign-objects\n"]

            def run(command, *, stdout, timeout, **kwargs):
                if command[-1] == "--list-cases":
                    return subprocess.CompletedProcess(command, 0, listed[0])
                return subprocess.CompletedProcess(command, 1)

            def args(name, case=None):
                return SimpleNamespace(test_program=sandbox, output=root / name, adapter=None, timeout=1,
                                       api_dump=False, case=case)

            with mock.patch.object(runner.subprocess, "run", side_effect=run), redirect_stdout(io.StringIO()):
                default = args("default")
                self.assertEqual(runner.run_checks(default), 1)
                report = json.loads((default.output / "manifest.json").read_text(encoding="utf-8"))
                self.assertEqual([run["case"] for run in report["runs"]],
                                 ["cancel-acquire-close", "foreign-objects"])
                self.assertIn("device-lost", report["notRun"])
                with self.assertRaisesRegex(ValueError, "does not offer device-lost"):
                    runner.run_checks(args("fault", ["device-lost"]))
                listed[0] = b"foreign-objects\nunknown-case\n"
                with self.assertRaisesRegex(ValueError, "does not match this runner: unknown-case"):
                    runner.run_checks(args("unknown"))


if __name__ == "__main__":
    unittest.main()
