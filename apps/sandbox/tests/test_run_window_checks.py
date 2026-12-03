"""CPU checks for the window runner's acceptance and failure reporting."""

import unittest

from apps.sandbox.tests import run_window_checks as runner
from apps.sandbox.tests.run_graph_overlay import QUADRANTS, check_samples
from tools.vulkan_layers import VALIDATION_LAYER
from tools.window_checks import check_releases


BASE_WSI = "base WSI (reacquire proof; device idle at shutdown)"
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


class WindowChecksTests(unittest.TestCase):
    def test_quadrants_report_inverted_row(self):
        points = [(136, 8), (408, 8), (136, 320), (408, 320)]
        samples = [{"client": xy, "rgb": rgb} for xy, rgb in zip(points, QUADRANTS[2:] + QUADRANTS[:2])]
        with self.assertRaisesRegex(ValueError, r"136, 8.*expected \(255, 0, 0\).*got \(0, 0, 255\)"):
            check_samples(samples, QUADRANTS)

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

    def test_dxgi_releases_buffers_before_publishing_the_replacement(self):
        retirement = "DXGI queue tail"
        old_release = "Released swapchain generation 1: "
        text = MINIMIZED_CLOSE.replace(old_release + "reacquire proof\n", "")
        text = text.replace("Swapchain generation 2:", old_release + retirement + "\nSwapchain generation 2:")
        self.assertEqual([record["release"] for record in check_releases(text, retirement)],
                         [retirement, "shutdown"])
        late = MINIMIZED_CLOSE.replace(old_release + "reacquire proof", old_release + retirement)
        with self.assertRaisesRegex(ValueError, "after publishing its replacement"):
            check_releases(late, retirement)

    def test_command_pools_stay_within_the_frame_slot_bound(self):
        pool = ("vkCreateCommandPool(device, pCreateInfo, pAllocator, pCommandPool) returns VkResult VK_SUCCESS (0):\n"
                "    device: VkDevice = D\n")
        budget = runner.MAX_COMMAND_POOLS
        calls = runner.check_api_dump(pool * budget, [], max_command_pools=budget)
        self.assertEqual(calls["commandPools"], budget)
        with self.assertRaisesRegex(ValueError, "command pools"):
            runner.check_api_dump(pool * (budget + 1), [], max_command_pools=budget)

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


if __name__ == "__main__":
    unittest.main()
