"""Exercise the standalone window verdict without requiring a display."""

import unittest

from src.app.tests.graphs.run_window import PANEL, TEXT, check_overlay, check_pixels, verify


class WindowChecks(unittest.TestCase):
    def test_obscured_or_stale_frame(self):
        blue = [{"client": [x, 1], "rgb": [0, 0, 255]} for x in range(6)]
        for missing in (None, blue[:-1]):
            with self.assertRaisesRegex(ValueError, "Missing or obscured"):
                check_pixels(missing, "blue")
        with self.assertRaisesRegex(ValueError, "Expected red"):
            check_pixels(blue, "red")
        check_pixels(blue, "blue")
        blue[-1]["rgb"] = [0, 0, 254]
        with self.assertRaisesRegex(ValueError, "Expected blue"):
            check_pixels(blue, "blue")

    def test_overlay_needs_input_and_text(self):
        green = [{"client": p, "rgb": [0, 255, 0]} for p in PANEL]
        black = [{"client": p, "rgb": [0, 0, 0]} for p in TEXT]
        white = [{"client": p, "rgb": [255, 255, 255]} for p in TEXT]
        for missing in (None, green, green + black, green + white):
            with self.assertRaises(ValueError):
                check_overlay(missing, "blue")
        visible = green + [white[i] if i < 20 and i % 2 == 0 else sample
                           for i, sample in enumerate(black)]
        check_overlay(visible, "blue")
        red = [{"client": p, "rgb": [255, 0, 0]} for p in TEXT]
        for case, invalid in (
                ("red background", green + white[:10] + red[10:]),
                ("repeated coordinate", visible[:-1] + [visible[-2]]),
                ("swapped coordinates", visible[:-2] + visible[-2:][::-1]),
                ("solid stroke", green + white[:10] + black[10:]),
                ("gray background", visible[:-1] + [dict(visible[-1], rgb=[64, 64, 64])]),
                ("too few bright points", green + black[:1] + visible[len(PANEL) + 1:])):
            with self.subTest(case=case), self.assertRaises(ValueError):
                check_overlay(invalid, "blue")
        check_overlay(visible, "blue")
        with self.assertRaisesRegex(ValueError, "Expected UI marker"):
            check_overlay(visible, "red")

    def test_completion_does_not_prove_retirement(self):
        log = """Selected adapter: Test (luid:0000000000000001)
Build configuration: Develop
Swapchain retirement: DXGI queue tail
D3D12 feature level: 12_2
Agility SDK package: test
Requested D3D12SDKVersion: test
Loaded D3D12SDKVersion: test
D3D12Core version: test
D3D12Core path: test
Swapchain generation 1: 640x360, RGBA8_UNORM, 2 images, FIFO
Cancelled first acquisition
Completed generation=1 point=1 color=blue present=presented
Completed generation=1 point=2 color=red present=presented
Released swapchain generation 1: DXGI queue tail
Swapchain generation 2: 704x400, RGBA8_UNORM, 2 images, FIFO
Completed generation=2 point=3 color=red present=presented
Released swapchain generation 2: DXGI queue tail
Swapchain generation 3: 768x448, RGBA8_UNORM, 2 images, FIFO
Completed generation=3 point=4 color=red present=presented
Paused
Released swapchain generation 3: DXGI queue tail
Swapchain generation 4: 768x448, RGBA8_UNORM, 2 images, FIFO
Completed generation=4 point=5 color=red present=presented
Awaiting close point=6 gpuPending=1
Close requested before Present
Completed generation=4 point=6 color=red present=presented
Released swapchain generation 4: shutdown
Shutdown complete
"""
        events = [{"generation": 1, "color": "blue"}] + [
            {"generation": generation, "color": "red"} for generation in (1, 2, 3, 4)]
        verify(log, "d3d12", True, events)
        for original, changed in (
                ("point=2", "point=1"),
                ("generation=3 point=4", "generation=2 point=4"),
                ("Close requested before Present", ""),
                ("Released swapchain generation 4: shutdown", ""),
                ("DXGI queue tail\nSwapchain generation 3", "shutdown\nSwapchain generation 3"),
                ("present=presented", "present=out-of-date")):
            with self.subTest(change=original), self.assertRaises(ValueError):
                verify(log.replace(original, changed), "d3d12", True, events)
