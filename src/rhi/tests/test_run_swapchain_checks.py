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
NATIVE_IDLE_FRAMES = """\
Acquired window image: acquisition 1, generation 1, image 0
Presented red: image 0, graphics timeline 1, generation 1, acquisition 1
Acquired window image: acquisition 2, generation 1, image 1
Presented cyan: image 1, graphics timeline 2, generation 1, acquisition 2
"""
NATIVE_IDLE_FAULT = "Vulkan wait fault: vkDeviceWaitIdle completed; returning VkResult -4\n"
NATIVE_IDLE_DIAGNOSTIC = (
    "vkDeviceWaitIdle: swapchain shutdown: device idle; last submitted timeline 2, "
    "last confirmed timeline 2; no unreturned image (VkResult -4)\n"
)
NATIVE_IDLE = (NATIVE_IDLE_FRAMES + NATIVE_IDLE_FAULT +
               "Released swapchain generation 1: shutdown\n" + NATIVE_IDLE_DIAGNOSTIC)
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
REBUILD_COLLECT_ERROR = GENERATION_1 + """\
Acquired window image: acquisition 1, generation 1, image 0
Presented red: image 0, graphics timeline 1, generation 1, acquisition 1
Vulkan wait fault: vkWaitForFences completed; returning VkResult -1
vkWaitForFences: retired swapchain presents (VkResult -1)
Swapchain generation 2: 640x360, BGRA8_SRGB, 2 images, FIFO
Released swapchain generation 1: present fences
Acquired window image: acquisition 2, generation 2, image 0
Presented red: image 0, graphics timeline 2, generation 2, acquisition 2
Acquired window image: acquisition 3, generation 2, image 1
Presented cyan: image 1, graphics timeline 3, generation 2, acquisition 3
Rebuild collection test: generation 2 stayed usable after the failed collection
Released swapchain generation 2: shutdown
"""
DXGI = runner.DXGI_RETIREMENT
DXGI_IDENTITY = """\
ORIGO_D3D12_VALIDATION probe checked 0
Selected adapter: Test GPU (luid:0102030405060708)
Build configuration: Develop
D3D12 feature level: 12_2
Swapchain retirement: DXGI queue tail
Agility SDK package: 1.619.5
Requested D3D12SDKVersion: 619
Loaded D3D12SDKVersion: 619
D3D12Core version: 1.619.5.0
D3D12Core path: C:\\test\\D3D12\\D3D12Core.dll
"""
DXGI_TEARDOWN = "ORIGO_D3D12_VALIDATION device checked 0\nORIGO_D3D12_VALIDATION dxgi checked 0\n"
DXGI_GENERATION_1 = "Swapchain generation 1: 640x360, RGBA8_UNORM, 2 images, FIFO\n"
DXGI_RECORD_REBUILD = DXGI_GENERATION_1 + """\
Acquired window image: acquisition 1, generation 1, image 0
Incomplete submissions rejected; completing the same list and image
Cancel test after record: returning the image with the recorded list
DXGI cancellation: same back buffer reacquired without Present
Released swapchain generation 1: DXGI queue tail
Swapchain generation 2: 640x360, RGBA8_UNORM, 2 images, FIFO
Window cancellation test passed: 0 cleanup submissions
Acquired window image: acquisition 3, generation 2, image 0
Presented red: image 0, graphics timeline 1, generation 2, acquisition 3
Acquired window image: acquisition 4, generation 2, image 1
Presented cyan: image 1, graphics timeline 2, generation 2, acquisition 4
Released swapchain generation 2: shutdown
"""
DXGI_ACQUIRE_CONTINUE = DXGI_GENERATION_1 + "".join(
    f"Acquired window image: acquisition {acquisition}, generation 1, image 1\n"
    "Cancel test after acquire: no command list recorded\n" for acquisition in range(1, 7)) + """\
DXGI cancellation: same back buffer reacquired without Present
Window cancellation test passed: 0 cleanup submissions
Acquired window image: acquisition 8, generation 1, image 1
Presented red: image 1, graphics timeline 1, generation 1, acquisition 8
Acquired window image: acquisition 9, generation 1, image 0
Presented cyan: image 0, graphics timeline 2, generation 1, acquisition 9
Released swapchain generation 1: shutdown
"""
DXGI_REBUILD_CHAIN = """\
DXGI CreateSwapChainForHwnd: 640x360, flags 0
Swapchain generation 1: 640x360, RGBA8_UNORM, 2 images, FIFO
Acquired window image: acquisition 1, generation 1, image 0
DXGI Present: interval 1, flags 0
Presented red: image 0, graphics timeline 1, generation 1, acquisition 1
Released swapchain generation 1: DXGI queue tail
DXGI ResizeBuffers: 672x376, flags 0
Swapchain generation 2: 672x376, RGBA8_UNORM, 2 images, FIFO
Acquired window image: acquisition 2, generation 2, image 0
DXGI Present: interval 1, flags 0
Presented red: image 0, graphics timeline 2, generation 2, acquisition 2
Released swapchain generation 2: DXGI queue tail
DXGI ResizeBuffers: 704x392, flags 0
Swapchain generation 3: 704x392, RGBA8_UNORM, 2 images, FIFO
Rebuild chain test: generations 1 and 2 presented once before rebuilding to generation 3
Acquired window image: acquisition 3, generation 3, image 0
DXGI Present: interval 1, flags 0
Presented red: image 0, graphics timeline 3, generation 3, acquisition 3
Acquired window image: acquisition 4, generation 3, image 1
DXGI Present: interval 1, flags 0
Presented cyan: image 1, graphics timeline 4, generation 3, acquisition 4
Released swapchain generation 3: shutdown
"""
DXGI_QUERY = "DXGI CheckFeatureSupport: PRESENT_ALLOW_TEARING "
DXGI_IMMEDIATE = DXGI_QUERY + "yes\n" + DXGI_REBUILD_CHAIN.replace("FIFO", "IMMEDIATE").replace(
    "interval 1, flags 0", "interval 0, flags 512").replace(", flags 0", ", flags 2048")


class SwapchainChecksTests(unittest.TestCase):
    def test_ctest_requires_the_expected_fault_evidence(self):
        identity = (
            "Selected adapter: Test GPU (00000000-0000-0000-0000-000000000001)\n"
            "Build configuration: Develop\nVulkan API: 1.4.0\nDriver version (raw): 1\n"
            "Graphics/present queue family: 0\n"
            f"Swapchain retirement: {BASE_WSI}\n"
            "Swapchain generation 1: 640x360, BGRA8_SRGB, 2 images, FIFO\n"
        )
        args = SimpleNamespace(test_program=Path("test.exe"), ctest_case=runner.NATIVE_SHUTDOWN,
                               backend="vulkan", adapter=None, timeout=1)
        log = identity + NATIVE_IDLE
        with mock.patch.object(runner.subprocess, "run") as run, redirect_stdout(io.StringIO()):
            run.return_value = subprocess.CompletedProcess([], 1, log.encode())
            self.assertEqual(runner.run_ctest_case(args), 0)
            without_fault = log.replace(NATIVE_IDLE_FAULT, "", 1)
            run.return_value = subprocess.CompletedProcess([], 1, without_fault.encode())
            with self.assertRaisesRegex(ValueError,
                                        "^Expected one error after completing the real Vulkan wait$"):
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

    def test_default_scenarios_require_fifo_on_every_generation(self):
        for retirement, initial in ((PRESENT_FENCES, GENERATION_1), (DXGI, DXGI_GENERATION_1)):
            foreign = runner.FOREIGN_REJECTED + "\n" + initial + NATIVE_IDLE_FRAMES + \
                "Released swapchain generation 1: shutdown\n"
            if retirement == DXGI:
                cancel = DXGI_RECORD_REBUILD.replace(runner.INCOMPLETE_REJECTED + "\n", "").replace(
                    runner.RECORD_RETURN, runner.ACQUIRE_RETURN)
            else:
                cancel = (initial + "Acquired window image: acquisition 1, generation 1, image 0\n"
                          "Cancel test after acquire: no command list recorded\n"
                          "cleanup: acquisition 1, generation 1, image 0, graphics timeline 1, present accepted\n"
                          "Released swapchain generation 1: present fences\n" + initial.replace("generation 1", "generation 2") +
                          "Window cancellation test passed: 1 cleanup submissions\n"
                          "Acquired window image: acquisition 2, generation 2, image 0\n"
                          "Presented red: image 0, graphics timeline 2, generation 2, acquisition 2\n"
                          "Acquired window image: acquisition 3, generation 2, image 1\n"
                          "Presented cyan: image 1, graphics timeline 3, generation 2, acquisition 3\n"
                          "Released swapchain generation 2: shutdown\n")
            for case, text in (("cancel-acquire-rebuild", cancel), ("foreign-objects", foreign)):
                with self.subTest(case=case, retirement=retirement):
                    runner.check_case(text, case, 0, retirement)
                    for wrong in ("IMMEDIATE", "MAILBOX"):
                        with self.assertRaisesRegex(ValueError, "FIFO"):
                            runner.check_case(text.replace("FIFO", wrong), case, 0, retirement)
            with self.assertRaisesRegex(ValueError, "FIFO"):
                runner.check_case(cancel.replace("FIFO", "IMMEDIATE", 1), "cancel-acquire-rebuild", 0, retirement)

    def test_native_fault_must_release_the_window_objects(self):
        text = GENERATION_1 + NATIVE_IDLE
        evidence = runner.check_case(text, runner.NATIVE_SHUTDOWN, 1, BASE_WSI)
        self.assertEqual(evidence["retainedUntilExit"], [])
        with self.assertRaisesRegex(ValueError, "Expected test exit 1"):
            runner.check_case(text, runner.NATIVE_SHUTDOWN, 0, BASE_WSI)
        with self.assertRaisesRegex(ValueError, "Teardown retained"):
            runner.check_case(text + "Retained Vulkan device until process exit\n",
                              runner.NATIVE_SHUTDOWN, 1, BASE_WSI)

    def test_unconfirmed_teardown_fails_on_both_backends(self):
        marker = "device teardown: completion unconfirmed (wait: timed out)\n"
        for text, case, exit_code, retirement in (
                (GENERATION_1 + NATIVE_IDLE, runner.NATIVE_SHUTDOWN, 1, BASE_WSI),
                (DXGI_RECORD_REBUILD, "cancel-record-rebuild", 0, DXGI)):
            with self.subTest(retirement=retirement):
                runner.check_case(text, case, exit_code, retirement)
                with self.assertRaisesRegex(ValueError, "^device teardown: completion unconfirmed"):
                    runner.check_case(text + marker, case, exit_code, retirement)

    def test_failed_rebuild_collection_keeps_the_new_generation(self):
        evidence = runner.check_case(REBUILD_COLLECT_ERROR, runner.NATIVE_REBUILD, 0, PRESENT_FENCES)
        self.assertEqual([release["release"] for release in evidence["generationReleases"]],
                         ["present fences", "shutdown"])
        late = REBUILD_COLLECT_ERROR.replace("Released swapchain generation 1: present fences\n", "").replace(
            "Released swapchain generation 2: shutdown\n",
            "Released swapchain generation 2: shutdown\nReleased swapchain generation 1: present fences\n")
        swapped = REBUILD_COLLECT_ERROR.replace("Presented red: image 0, graphics timeline 2",
                                                "Presented cyan: image 0, graphics timeline 2")
        for text, error in ((late, "Old generation 1 was not released"),
                            (swapped, "red then cyan after the failed collection"),
                            (REBUILD_COLLECT_ERROR.replace("returning VkResult -1", "returning VkResult -4"),
                             "one error after completing")):
            with self.subTest(error=error), self.assertRaisesRegex(ValueError, error):
                runner.check_case(text, runner.NATIVE_REBUILD, 0, PRESENT_FENCES)

    def test_shutdown_only_fault_must_follow_successful_presentations(self):
        text = GENERATION_1 + NATIVE_IDLE
        self.assertEqual(runner.check_shutdown_fault(text)["confirmedTimelineValue"], 2)
        with self.assertRaisesRegex(ValueError, "final drain failure diagnostic"):
            runner.check_shutdown_fault(GENERATION_1 + NATIVE_IDLE_FRAMES + NATIVE_IDLE_FAULT)
        with self.assertRaisesRegex(ValueError, "only during the swapchain's final drain"):
            runner.check_shutdown_fault(GENERATION_1 + NATIVE_IDLE_FAULT + NATIVE_IDLE_FRAMES + NATIVE_IDLE_DIAGNOSTIC)
        with self.assertRaisesRegex(ValueError, "unexpected confirmed point"):
            runner.check_shutdown_fault(text.replace("confirmed timeline 2", "confirmed timeline 1"))

    def test_rebuild_chain_requires_exact_present_mode_on_every_generation(self):
        fenced = REBUILD_CHAIN.replace("reacquire proof", "present fences").replace(
            "generation 2: 640x360", "generation 2: 672x376")
        for mode in ("FIFO", "MAILBOX", "IMMEDIATE"):
            with self.subTest(mode=mode):
                text = fenced.replace("FIFO", mode)
                self.assertTrue(runner.check_rebuild_chain(text, mode.lower(), PRESENT_FENCES)["frames"])
                for wrong in ("FIFO", "MAILBOX", "IMMEDIATE", "UNKNOWN", mode + "_EXTRA"):
                    if wrong == mode:
                        continue
                    changed = text.replace(f"generation 2: 672x376, BGRA8_SRGB, 2 images, {mode}",
                                           f"generation 2: 672x376, BGRA8_SRGB, 2 images, {wrong}")
                    with self.subTest(wrong=wrong), self.assertRaisesRegex(ValueError, "requested present mode"):
                        runner.check_rebuild_chain(changed, mode.lower(), PRESENT_FENCES)

    def test_immediate_requires_fences_exact_modes_and_two_resizes(self):
        chain = REBUILD_CHAIN.replace("reacquire proof", "present fences").replace("FIFO", "IMMEDIATE")
        chain = chain.replace("generation 2: 640x360", "generation 2: 672x376").replace(
            "generation 3: 640x360", "generation 3: 704x392")
        probe = "Vulkan surface IMMEDIATE: yes\nVulkan swapchain create: IMMEDIATE\n"
        text = chain.replace("Swapchain generation", probe + "Swapchain generation")
        case = "rebuild-chain-immediate"
        self.assertTrue(runner.check_case(text, case, 0, PRESENT_FENCES)["frames"])
        for bad in (text.replace("672x376", "640x360"), text.replace(probe, "", 1),
                    text.replace("create: IMMEDIATE", "create: FIFO", 1),
                    text.replace("IMMEDIATE: yes", "IMMEDIATE: no", 1),
                    text.replace("Released swapchain generation 2: present fences\n", ""),
                    text.replace("generation 1: present fences", "generation 1: reacquire proof")):
            with self.subTest(bad=bad), self.assertRaises(ValueError):
                runner.check_case(bad, case, 0, PRESENT_FENCES)
        for retirement in (BASE_WSI, DXGI):
            with self.subTest(retirement=retirement), self.assertRaises(ValueError):
                runner.check_case(text, case, 0, retirement)

    def test_immediate_rejection_requires_independent_evidence_and_clean_shutdown(self):
        case = "rebuild-chain-immediate"
        fences = "create swapchain: IMMEDIATE needs present fences to release old generations, and this device has none\n"
        surface = "create swapchain: the surface does not support IMMEDIATE\n"
        absent = "Vulkan surface IMMEDIATE: no\n"
        for retirement, text in ((BASE_WSI, fences), (PRESENT_FENCES, absent + surface)):
            evidence = runner.check_case(text, case, 3, retirement)
            self.assertTrue(evidence["immediateRejected"])
            self.assertEqual(evidence["frames"], [])
            for code in (0, 1, 77):
                with self.subTest(code=code), self.assertRaises(ValueError):
                    runner.check_case(text, case, code, retirement)
            for extra in ("Swapchain generation 1: 640x360, BGRA8_SRGB, 2 images, FIFO",
                          "Vulkan swapchain create: IMMEDIATE", "Acquired window image: acquisition 1, generation 1, image 0",
                          "Presented red: image 0, graphics timeline 1, generation 1, acquisition 1",
                          "vkGetPhysicalDeviceSurfacePresentModesKHR: GPU (VkResult -1)",
                          "vkDeviceWaitIdle: device lost (VkResult -4)", "device shutdown: failed",
                          "device teardown: completion unconfirmed", "Retained Vulkan device until process exit"):
                with self.subTest(extra=extra), self.assertRaises(ValueError):
                    runner.check_case(text + extra + "\n", case, 3, retirement)
        for bad in ("", fences, surface, absent + fences, "Vulkan surface IMMEDIATE: yes\n" + surface):
            with self.subTest(bad=bad), self.assertRaises(ValueError):
                runner.check_case(bad, case, 3, PRESENT_FENCES)

    def test_native_rebuild_requires_matching_creation_and_completed_present_fences(self):
        def call(name, result=runner.VK_SUCCESS, **fields):
            args = "".join(f"    {key}: type = {value}\n" for key, value in fields.items())
            return f"{name}() returns {result}:\n{args}\n"

        def generation(number, handle, old):
            return (call("vkCreateSwapchainKHR", device="D", surface="W", width=640, height=360,
                         oldSwapchain=old, pSwapchain=handle, presentMode="VK_PRESENT_MODE_IMMEDIATE_KHR") +
                    f"Swapchain generation {number}: 640x360, BGRA8_SRGB, 2 images, IMMEDIATE\n")

        def present(number, handle, fence, result=runner.VK_SUCCESS):
            native = call("vkQueuePresentKHR", result, swapchainCount=1, **{"pSwapchains[0]": handle})
            if fence:
                native = native[:-1] + f"    swapchainCount: type = 1\n    pFences[0]: type = {fence}\n\n"
            frame = number if number < 3 else 3
            return (native + f"Presented red: image 0, graphics timeline {number}, "
                    f"generation {frame}, acquisition {number}\n")

        def wait(fence, count=1, wait_all=1):
            fields = {"pFences[0]": fence}
            if count == 2:
                fields["pFences[1]"] = "other"
            return call("vkWaitForFences", fenceCount=count, waitAll=wait_all, **fields)

        def release(number, handle, fence):
            reason = "shutdown" if number == 3 else "present fences" if fence else "reacquire proof"
            settle = wait(fence) + call("vkDestroyFence", fence=fence) if fence else ""
            return (settle + call("vkDestroySwapchainKHR", swapchain=handle) +
                    f"Released swapchain generation {number}: {reason}\n")

        # The third generation recycles both handles from the first after its destruction.
        reset = call("vkResetFences", fenceCount=1, **{"pFences[0]": "A"})
        second = present(2, "Y", "B")
        text = (generation(1, "X", "0") + present(1, "X", "A") + generation(2, "Y", "X") +
                release(1, "X", "A") + second + generation(3, "X", "Y") + release(2, "Y", "B") +
                present(3, "X", "A") + wait("A") + reset + present(4, "X", "A") + release(3, "X", "A"))
        frames = [{"generation": n} for n in (1, 2, 3, 3)]
        marker = "Released swapchain generation 2: present fences\n"
        stale = "VkResult VK_ERROR_OUT_OF_DATE_KHR (-1000001004)"
        for mode in ("immediate", "fifo", "mailbox"):
            def check(log):
                return runner.check_rebuild_api_dump(log.replace("IMMEDIATE", mode.upper()), mode, frames, PRESENT_FENCES)

            with self.subTest(mode=mode):
                self.assertEqual(check(text)["presentFences"], ["A", "B", "A", "A"])
                for fault, bad in (
                    ("predecessor", text.replace("oldSwapchain: type = X", "oldSwapchain: type = Z")),
                    ("wrong fence", text.replace(second, present(2, "Y", "A"))),
                    ("no fence or wait", text.replace(second, present(2, "Y", None)).replace(wait("B"), "")),
                    ("no reset", text.replace(reset, "")),
                    ("timeout", text.replace(wait("A"), wait("A").replace(runner.VK_SUCCESS, runner.VK_TIMEOUT), 1)),
                    ("early release", text.replace(marker, "").replace(second, marker + second)),
                    ("release before wait", text.replace(marker, "").replace(wait("B"), marker + wait("B"))),
                    ("out of date", text.replace(second, present(2, "Y", "B", stale))),
                    ("wait any", text.replace(wait("B"), wait("B", 2, 0))),
                    ("wrong count", text.replace(wait("B"), wait("B", 2, 1))),
                    ("wrong semantics", text.replace(wait("B"), wait("B", 1, 0))),
                ):
                    with self.subTest(fault=fault), self.assertRaises(ValueError):
                        check(bad)
        middle = generation(2, "Y", "X")
        wrong = middle.replace("VK_PRESENT_MODE_IMMEDIATE_KHR", "VK_PRESENT_MODE_FIFO_KHR")
        with self.assertRaisesRegex(ValueError, "Native swapchain present mode"):
            runner.check_rebuild_api_dump(text.replace(middle, wrong), "immediate", frames, PRESENT_FENCES)
        with self.assertRaises(ValueError):
            runner.check_rebuild_api_dump(text, "immediate", [], PRESENT_FENCES)

        base = (generation(1, "X", "0") + present(1, "X", None) + generation(2, "Y", "X") +
                present(2, "Y", None) + generation(3, "Z", "Y") + present(3, "Z", None) +
                release(1, "X", None) + release(2, "Y", None) + present(4, "Z", None) + release(3, "Z", None))
        fifo = base.replace("IMMEDIATE", "FIFO")
        self.assertEqual(runner.check_rebuild_api_dump(fifo, "fifo", frames, BASE_WSI)["presentFences"], [])
        with self.assertRaises(ValueError):
            runner.check_rebuild_api_dump(fifo, "fifo", frames, PRESENT_FENCES)
        with self.assertRaises(ValueError):
            runner.check_rebuild_api_dump(base, "immediate", frames, BASE_WSI)

    def test_rebuild_chain_releases_both_old_generations_from_the_third(self):
        evidence = runner.check_rebuild_chain(REBUILD_CHAIN, "fifo", BASE_WSI)
        self.assertEqual([release["release"] for release in evidence["generationReleases"]],
                         ["reacquire proof", "reacquire proof", "shutdown"])
        fenced = REBUILD_CHAIN.replace("reacquire proof", "present fences")
        self.assertFalse(runner.check_rebuild_chain(fenced, "fifo", PRESENT_FENCES)["mailboxRejected"])
        release = "Released swapchain generation 2: present fences\n"
        early = fenced.replace(release, "").replace("Acquired window image: acquisition 2",
                                                    release + "Acquired window image: acquisition 2")
        with self.assertRaisesRegex(ValueError, "before its last presentation"):
            runner.check_rebuild_chain(early, "fifo", PRESENT_FENCES)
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
            program = root / "swapchain.exe"
            program.write_bytes(b"swapchain fixture")
            args = SimpleNamespace(test_program=program, output=root / "run", backend="vulkan", adapter=None,
                                   timeout=1, api_dump=False, case=[runner.NATIVE_REBUILD, runner.NATIVE_SHUTDOWN])

            def run(command, *, stdout, timeout, **kwargs):
                if command[-1] == "--list-cases":
                    return subprocess.CompletedProcess(command, 0, "\n".join(runner.CASES).encode())
                stdout.write(b"partial swapchain log\n")
                if command[-1] == runner.NATIVE_REBUILD:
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
                self.assertEqual((args.output / case["log"]).read_bytes(), b"partial swapchain log\n")

    def test_default_cases_follow_the_test_program_list(self):
        with tempfile.TemporaryDirectory() as temp:
            root = Path(temp)
            program = root / "swapchain.exe"
            program.write_bytes(b"swapchain fixture")
            listed = [b"cancel-acquire-close\nforeign-objects\n"]

            def run(command, *, stdout, timeout, **kwargs):
                if command[-1] == "--list-cases":
                    return subprocess.CompletedProcess(command, 0, listed[0])
                return subprocess.CompletedProcess(command, 1)

            def args(name, case=None):
                return SimpleNamespace(test_program=program, output=root / name, backend="vulkan", adapter=None,
                                       timeout=1, api_dump=False, case=case)

            with mock.patch.object(runner.subprocess, "run", side_effect=run), redirect_stdout(io.StringIO()):
                default = args("default")
                self.assertEqual(runner.run_checks(default), 1)
                report = json.loads((default.output / "manifest.json").read_text(encoding="utf-8"))
                self.assertEqual([run["case"] for run in report["runs"]],
                                 ["cancel-acquire-close", "foreign-objects"])
                self.assertIn(runner.NATIVE_SHUTDOWN, report["notRun"])
                with self.assertRaisesRegex(ValueError, f"does not offer {runner.NATIVE_SHUTDOWN}"):
                    runner.run_checks(args("fault", [runner.NATIVE_SHUTDOWN]))
                listed[0] = b"foreign-objects\nunknown-case\n"
                with self.assertRaisesRegex(ValueError, "does not match this runner: unknown-case"):
                    runner.run_checks(args("unknown"))

    def test_dxgi_cancellation_releases_the_image_without_a_submission(self):
        evidence = runner.check_case(DXGI_RECORD_REBUILD, "cancel-record-rebuild", 0, DXGI)
        self.assertEqual((evidence["cleanupCount"], evidence["reacquiredImageIndex"]), (0, 0))
        self.assertEqual([release["release"] for release in evidence["generationReleases"]],
                         [DXGI, "shutdown"])
        self.assertEqual([frame["graphicsTimelineValue"] for frame in evidence["frames"]], [1, 2])
        late = DXGI_RECORD_REBUILD.replace("Released swapchain generation 1: DXGI queue tail\n", "").replace(
            "Window cancellation test passed", "Released swapchain generation 1: DXGI queue tail\n"
                                               "Window cancellation test passed")
        for text, error in (
            (DXGI_RECORD_REBUILD.replace(runner.DXGI_REACQUIRED + "\n", ""), "was not reacquired"),
            (DXGI_RECORD_REBUILD.replace(runner.INCOMPLETE_REJECTED + "\n", ""), "rejected list and image"),
            (DXGI_RECORD_REBUILD.replace(": 0 cleanup", ": 1 cleanup"), "reported cleanup submissions"),
            (DXGI_RECORD_REBUILD.replace(
                "Released swapchain generation 1",
                "cleanup: acquisition 1, generation 1, image 0, graphics timeline 1, present accepted\n"
                "Released swapchain generation 1"), "submitted or presented"),
            (DXGI_RECORD_REBUILD.replace("graphics timeline 1,", "graphics timeline 2,"), "take timeline 1"),
            (late, "kept generation 1 after publishing"),
        ):
            with self.subTest(error=error), self.assertRaisesRegex(ValueError, error):
                runner.check_case(text, "cancel-record-rebuild", 0, DXGI)
        with self.assertRaisesRegex(ValueError, "Expected test exit 0"):
            runner.check_case(DXGI_RECORD_REBUILD, "cancel-record-rebuild", 1, DXGI)
        with self.assertRaisesRegex(ValueError, "requires the Vulkan backend"):
            runner.check_case(DXGI_RECORD_REBUILD, runner.NATIVE_SHUTDOWN, 0, DXGI)

    def test_dxgi_continue_reacquires_the_same_back_buffer(self):
        evidence = runner.check_case(DXGI_ACQUIRE_CONTINUE, "cancel-acquire-continue", 0, DXGI)
        self.assertEqual((evidence["releasedAcquisitions"], evidence["reacquiredImageIndex"]), (6, 1))
        moved = DXGI_ACQUIRE_CONTINUE.replace("acquisition 3, generation 1, image 1",
                                              "acquisition 3, generation 1, image 0")
        for text, case, error in (
            (moved, "cancel-acquire-continue", "advanced the back buffer"),
            (DXGI_ACQUIRE_CONTINUE, "cancel-record-continue", "requested release path"),
            (DXGI_ACQUIRE_CONTINUE.replace("Presented cyan", "Presented red"), "cancel-acquire-continue",
             "red then cyan"),
            (DXGI_ACQUIRE_CONTINUE, "cancel-acquire-close", "requested release path"),
        ):
            with self.subTest(case=case, error=error), self.assertRaisesRegex(ValueError, error):
                runner.check_case(text, case, 0, DXGI)

    def test_dxgi_rebuild_chain_resizes_and_retires_each_generation_in_its_rebuild(self):
        evidence = runner.check_case(DXGI_REBUILD_CHAIN, "rebuild-chain-fifo", 0, DXGI)
        self.assertEqual([release["release"] for release in evidence["generationReleases"]],
                         [DXGI, DXGI, "shutdown"])
        for text, error in (
            (DXGI_REBUILD_CHAIN.replace("672x376", "640x360"), "did not resize"),
            (DXGI_REBUILD_CHAIN.replace("generation 2: DXGI queue tail", "generation 2: shutdown"),
             "before publishing their replacements"),
        ):
            with self.subTest(error=error), self.assertRaisesRegex(ValueError, error):
                runner.check_case(text, "rebuild-chain-fifo", 0, DXGI)
        rejected = runner.DXGI_MAILBOX_REJECTED + "\n"
        self.assertTrue(runner.check_case(rejected, "rebuild-chain-mailbox", 0, DXGI)["mailboxRejected"])
        with self.assertRaisesRegex(ValueError, "Expected test exit 0"):
            runner.check_case(rejected, "rebuild-chain-mailbox", 1, DXGI)
        with self.assertRaisesRegex(ValueError, "was not rejected"):
            runner.check_case(DXGI_REBUILD_CHAIN, "rebuild-chain-mailbox", 0, DXGI)

    def test_dxgi_native_parameters_follow_each_generation(self):
        text = DXGI_IMMEDIATE
        case = "rebuild-chain-immediate"
        result = runner.check_case(text, case, 0, DXGI)
        self.assertFalse(result["immediateRejected"])
        self.assertEqual(len(result["frames"]), 4)
        present = "DXGI Present: interval 0, flags 512\n"
        resize = "DXGI ResizeBuffers: 672x376, flags 2048\n"
        for bad in (text.replace(DXGI_QUERY + "yes\n", ""), DXGI_QUERY + "yes\n" + text,
                    text.replace("yes", "failed"), text.replace("yes", "no"),
                    text.replace("IMMEDIATE", "FIFO", 1), text.replace("flags 2048", "flags 0", 1),
                    text.replace(resize, ""), text.replace(resize, resize.replace("2048", "512")),
                    text.replace("704x392, flags 2048", "704x392, flags 0"),
                    text.replace("672x376, flags", "704x392, flags"),
                    resize + text.replace(resize, ""), text.replace(present, "", 1), text + present,
                    text.replace(present, present.replace("512", "2048"), 1),
                    text.replace(present, present.replace("512", "0")),
                    text.replace(present + "Presented cyan", "DXGI Present: interval 1, flags 0\nPresented cyan"),
                    DXGI_QUERY + "yes\n" + DXGI_REBUILD_CHAIN.replace("FIFO", "IMMEDIATE")):
            with self.subTest(bad=bad), self.assertRaises(ValueError):
                runner.check_case(bad, case, 0, DXGI)
        for bad in (DXGI_QUERY + "yes\n" + DXGI_REBUILD_CHAIN,
                    DXGI_REBUILD_CHAIN.replace("interval 1", "interval 0", 1),
                    DXGI_REBUILD_CHAIN.replace("flags 0", "flags 2048", 1)):
            with self.subTest(bad=bad), self.assertRaises(ValueError):
                runner.check_case(bad, "rebuild-chain-fifo", 0, DXGI)

    def test_dxgi_rejection_requires_a_negative_tearing_query_and_no_window_work(self):
        case = "rebuild-chain-immediate"
        query = DXGI_QUERY + "no\n"
        reason = "create swapchain: DXGI does not support tearing for IMMEDIATE\n"
        text = query + reason
        result = runner.check_case(text, case, 3, DXGI)
        self.assertTrue(result["immediateRejected"])
        self.assertEqual(result["frames"], [])
        for code in (0, 1, 77):
            with self.subTest(code=code), self.assertRaises(ValueError):
                runner.check_case(text, case, code, DXGI)
        for bad in ("", reason, query, reason + query, query + text, text.replace("no\n", "yes\n"),
                    text.replace("no\n", "failed\n"), text + "DXGI CreateSwapChainForHwnd: 640x360, flags 0\n",
                    text + "DXGI Present: interval 0, flags 512\n", text + DXGI_GENERATION_1,
                    text + "Acquired window image: acquisition 1, generation 1, image 0\n",
                    text + "IDXGIFactory5::CheckFeatureSupport: tearing (HRESULT 0x80004005)\n",
                    text + "ID3D12CommandQueue::Signal: device lost (HRESULT 0x887A0005)\n",
                    text + "device shutdown: failed\n", text + "Retained D3D12 device until process exit\n",
                    text + "device lost\n", text + "swapchain teardown: failed\n",
                    text + "WaitForSingleObject: timed out (HRESULT 0x800705B4)\n"):
            with self.subTest(bad=bad), self.assertRaises(ValueError):
                runner.check_case(bad, case, 3, DXGI)

    def test_dxgi_tearing_rejection_is_not_a_failed_or_successful_presentation(self):
        with tempfile.TemporaryDirectory() as temp:
            root = Path(temp)
            program = root / "test.exe"
            program.write_bytes(b"test fixture")
            log = (DXGI_IDENTITY + DXGI_QUERY + "no\n" +
                   "create swapchain: DXGI does not support tearing for IMMEDIATE\n" + DXGI_TEARDOWN)

            def run(command, *, stdout, **kwargs):
                if command[-1] == "--list-cases":
                    return subprocess.CompletedProcess(command, 0, b"rebuild-chain-immediate\n")
                stdout.write(log.encode())
                return subprocess.CompletedProcess(command, 3)

            args = SimpleNamespace(test_program=program, output=root / "run", backend="d3d12", adapter=None,
                                   timeout=1, api_dump=False, case=None)
            with mock.patch.object(runner.subprocess, "run", side_effect=run), redirect_stdout(io.StringIO()):
                self.assertEqual(runner.run_checks(args), 0)
            report = json.loads((args.output / "manifest.json").read_text(encoding="utf-8"))
            entry, = report["runs"]
            self.assertEqual((entry["expectedTestExitCode"], entry["testExitCode"]), (3, 3))
            self.assertTrue(entry["immediateRejected"])
            self.assertEqual(entry["frames"], [])

    def test_strict_d3d12_validation_allows_no_messages(self):
        text = DXGI_IDENTITY + DXGI_TEARDOWN
        self.assertEqual(runner.check_d3d12_validation(text, "cancel-acquire-close")["observedMessageCounts"],
                         {"probe": [0], "device": [0], "dxgi": [0]})
        warning = "ORIGO_D3D12_VALIDATION device allowed warning 820 ClearRenderTargetView mismatch\n"
        error = "ORIGO_D3D12_VALIDATION dxgi failed: message 1 Present on an occluded window\n"
        for case, text, message in (
            ("cancel-acquire-close", DXGI_IDENTITY + warning + DXGI_TEARDOWN, "allowed warning 820"),
            ("cancel-acquire-close", DXGI_IDENTITY + error + DXGI_TEARDOWN, "dxgi failed"),
            ("cancel-acquire-close", DXGI_IDENTITY, "Expected Debug Layer evidence"),
            ("foreign-objects", text, "Expected Debug Layer evidence"),
        ):
            with self.subTest(message=message), self.assertRaisesRegex(ValueError, message):
                runner.check_d3d12_validation(text, case)
        foreign = DXGI_IDENTITY + "ORIGO_D3D12_VALIDATION dxgi checked 0\n" + DXGI_TEARDOWN
        self.assertEqual(runner.check_d3d12_validation(foreign, "foreign-objects")["observedMessageCounts"]["dxgi"],
                         [0, 0])

    def test_d3d12_ctest_enables_the_debug_layer_and_checks_the_logs(self):
        log = DXGI_IDENTITY + DXGI_RECORD_REBUILD + DXGI_TEARDOWN
        args = SimpleNamespace(test_program=Path("test.exe"), ctest_case="cancel-record-rebuild",
                               backend="d3d12", adapter="luid:0102030405060708", timeout=1,
                               no_debug_layer=False)
        with mock.patch.object(runner.subprocess, "run") as run, redirect_stdout(io.StringIO()):
            run.return_value = subprocess.CompletedProcess([], 0, log.encode())
            self.assertEqual(runner.run_ctest_case(args), 0)
            command = run.call_args.args[0]
            self.assertEqual(command[1:], ["cancel-record-rebuild", "--backend", "d3d12",
                                           "--adapter", "luid:0102030405060708"])
            self.assertEqual(run.call_args.kwargs["env"]["ORIGO_D3D12_DEBUG_LAYER"], "1")
            failed = log.replace(DXGI_TEARDOWN, "ORIGO_D3D12_VALIDATION device failed: message 1331 barrier\n"
                                 + DXGI_TEARDOWN)
            run.return_value = subprocess.CompletedProcess([], 0, failed.encode())
            with self.assertRaisesRegex(ValueError, "message 1331"):
                runner.run_ctest_case(args)
            run.return_value = subprocess.CompletedProcess([], 0, log.encode())
            with self.assertRaisesRegex(ValueError, "different adapter"):
                runner.run_ctest_case(SimpleNamespace(**{**vars(args), "adapter": "luid:0000000000000001"}))

            args.no_debug_layer = True
            with self.assertRaisesRegex(ValueError, "without the Debug Layer"):
                runner.run_ctest_case(args)
            quiet = "".join(line for line in log.splitlines(keepends=True)
                            if not line.startswith(runner.D3D12_PREFIX))
            run.return_value = subprocess.CompletedProcess([], 0, quiet.encode())
            self.assertEqual(runner.run_ctest_case(args), 0)
            self.assertEqual(run.call_args.kwargs["env"]["ORIGO_D3D12_DEBUG_LAYER"], "0")

    def test_d3d12_suite_runs_only_the_dxgi_cases_with_the_debug_layer(self):
        with tempfile.TemporaryDirectory() as temp:
            root = Path(temp)
            program = root / "test.exe"
            program.write_bytes(b"test fixture")
            commands = []

            def run(command, *, stdout, timeout, **kwargs):
                if command[-1] == "--list-cases":
                    return subprocess.CompletedProcess(command, 0, "\n".join(runner.CASES).encode())
                commands.append((command, kwargs["env"]["ORIGO_D3D12_DEBUG_LAYER"]))
                return subprocess.CompletedProcess(command, 1)

            args = SimpleNamespace(test_program=program, output=root / "run", backend="d3d12", adapter=None,
                                   timeout=1, api_dump=False, case=None)
            with mock.patch.object(runner.subprocess, "run", side_effect=run), redirect_stdout(io.StringIO()):
                self.assertEqual(runner.run_checks(args), 1)
            report = json.loads((args.output / "manifest.json").read_text(encoding="utf-8"))
            self.assertEqual([run["case"] for run in report["runs"]], list(runner.DXGI_CASES))
            self.assertEqual(report["layerEnvironment"], {"debug-layer": {"ORIGO_D3D12_DEBUG_LAYER": "1"}})
            self.assertTrue(all(command[2:4] == ["--backend", "d3d12"] and env == "1"
                                for command, env in commands))


if __name__ == "__main__":
    unittest.main()
