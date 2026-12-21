"""Check the desktop pixel verdict without taking over the input desktop."""

import unittest

from src.app.tests.graphs.run_composition import TEXT_POINTS, check_pixels, check_shutdown


class CompositionShutdown(unittest.TestCase):
    def test_final_release_must_follow_the_last_frame(self):
        first = "Composition swapchain generation 1\nComposed 640x360 generation=1 inspector=0 producer=2 output=3\n"
        second = "Composition swapchain generation 2\nComposed 768x448 generation=2 inspector=1 producer=4 output=5\n"
        old = "Released swapchain generation 1: DXGI queue tail\n"
        final = "Released swapchain generation 2: shutdown\n"
        check_shutdown(first + old + second + final)
        with self.assertRaisesRegex(ValueError, "exactly once"):
            check_shutdown(first + second + final)
        with self.assertRaisesRegex(ValueError, "released twice"):
            check_shutdown(first + old + second + final + final)
        with self.assertRaisesRegex(ValueError, "after the last frame"):
            check_shutdown(first + old + final + second)
        with self.assertRaisesRegex(ValueError, "at shutdown"):
            check_shutdown(first + old + second + final.replace("shutdown", "DXGI queue tail"))

    def test_expired_generation_still_needs_a_release(self):
        unused = "Composition swapchain generation 1\nComposition expired generation 1\n"
        released = "Released swapchain generation 1: no queued present\n"
        current = "Composition swapchain generation 2\n"
        frame = "Composed 640x360 generation=2 inspector=0 producer=3 output=4\n"
        final = "Released swapchain generation 2: shutdown\n"
        check_shutdown(unused + released + current + frame + final)
        with self.assertRaisesRegex(ValueError, "exactly once"):
            check_shutdown(unused + current + frame + final)
        with self.assertRaisesRegex(ValueError, "exactly once"):
            check_shutdown(released + current + frame + final)
        with self.assertRaisesRegex(ValueError, "wrong generation"):
            check_shutdown(unused + released + current + frame.replace("=2 ", "=1 ") + frame + final)
        with self.assertRaisesRegex(ValueError, "final generation"):
            check_shutdown(unused + released + current + final)

    def test_successful_release_cannot_hide_diagnostics(self):
        log = ("Composition swapchain generation 1\n"
               "Composed 640x360 generation=1 inspector=0 producer=2 output=3\n"
               "Released swapchain generation 1: shutdown\n")
        check_shutdown(log)
        for warning in ("device teardown: completion unconfirmed", "Validation Warning: VUID-test",
                        "SYNC-HAZARD-READ-AFTER-WRITE"):
            with self.subTest(warning=warning), self.assertRaisesRegex(ValueError, warning):
                check_shutdown(log + warning + "\n")


class CompositionPixels(unittest.TestCase):
    def setUp(self):
        corners = [(12, 12), (628, 12), (12, 348), (628, 348)]
        colors = [(255, 0, 0), (0, 255, 0), (0, 0, 255), (255, 255, 0)]
        self.samples = [{"client": xy, "rgb": rgb} for xy, rgb in zip(corners, colors)]
        self.samples.extend({"client": xy, "rgb": colors[0]} for xy in TEXT_POINTS)

    def test_inverted_rows_report_first_corner(self):
        samples = self.samples
        inverted = [corner["rgb"] for corner in samples[2:4] + samples[:2]]
        for corner, rgb in zip(samples, inverted):
            corner["rgb"] = rgb
        with self.assertRaisesRegex(ValueError, r"12, 12.*expected \(255, 0, 0\).*got \(0, 0, 255\)"):
            check_pixels(samples, False)

    def test_hidden_inspector_must_restore_the_background(self):
        check_pixels(self.samples, False)
        for sample in self.samples[4:24]:
            sample["rgb"] = (255, 255, 255)
        check_pixels(self.samples, True)
        with self.assertRaisesRegex(ValueError, r"40, 41.*expected \(255, 0, 0\)"):
            check_pixels(self.samples, False)

    def test_blank_and_solid_regions_are_not_text(self):
        for rgb in ((20, 20, 20), (255, 255, 255)):
            with self.subTest(rgb=rgb):
                for sample in self.samples[4:]:
                    sample["rgb"] = rgb
                with self.assertRaisesRegex(ValueError, "Inspector text"):
                    check_pixels(self.samples, True)

    def test_obscured_or_partial_capture_is_not_a_pass(self):
        for samples in (None, self.samples[:-1]):
            with self.assertRaisesRegex(ValueError, "unavailable"):
                check_pixels(samples, False)
