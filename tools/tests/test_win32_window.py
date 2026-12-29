"""Check window targeting and runner imports without opening a desktop window."""

import ctypes as c
from ctypes import wintypes as w
import io
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import Mock, call

from tools.win32_window import (
    BitmapInfoHeader, MK_LBUTTON, VK_RETURN, WM_CLOSE, WM_KEYDOWN, WM_KEYUP, WM_LBUTTONDOWN, Win32Window,
)
from tools.window_checks import WindowDriver


ROOT = Path(__file__).resolve().parents[2]


class WindowTargetTests(unittest.TestCase):
    def setUp(self):
        # Simulate HWND reuse without posting input to the real desktop.
        self.windows = {1: (42, "Test", True), 2: (43, "Test", True),
                        3: (42, "TestExtra", True), 4: (42, "Test", False)}

        def owner(hwnd, pid):
            if pid is not None:
                c.cast(pid, c.POINTER(w.DWORD))[0] = self.windows[hwnd][0]
            return 7

        def window_class(hwnd, name, size):
            name.value = self.windows[hwnd][1][:size - 1]
            return len(name.value)

        window = self.window = Win32Window.__new__(Win32Window)
        window._pid, window._window_class, window._hwnd = 42, "Test", None
        window._visit = lambda visit: visit
        window._enum = lambda visit, arg: all(visit(hwnd, arg) for hwnd in self.windows)
        window._owner = owner
        window._class = window_class
        window._visible = lambda hwnd: self.windows[hwnd][2]
        window._post = Mock(return_value=True)

    def test_only_visible_exact_class_in_child_receives_input(self):
        self.assertTrue(self.window.find())
        self.assertEqual(self.window.handle(), 1)
        self.window.close()
        self.window._post.assert_called_once_with(1, WM_CLOSE, 0, 0)

    def test_reused_handle_requires_fresh_lookup(self):
        for replacement in ((43, "Test", True), (42, "Other", True)):
            with self.subTest(replacement=replacement):
                self.windows[1] = (42, "Test", True)
                self.assertTrue(self.window.find())
                self.windows[1] = replacement
                with self.assertRaises(OSError):
                    self.window.click(2, 3)
                self.window._post.assert_not_called()
                self.assertFalse(self.window.find())

    def test_click_rechecks_owner_before_release(self):
        def replace_window(*args):
            self.windows[1] = (43, "Test", True)
            return True

        self.assertTrue(self.window.find())
        self.window._post.side_effect = replace_window
        with self.assertRaises(OSError):
            self.window.click(2, 3)
        self.window._post.assert_called_once_with(1, WM_LBUTTONDOWN, MK_LBUTTON, (3 << 16) | 2)

    def test_held_enter_and_fresh_enter_have_distinct_key_state(self):
        self.assertTrue(self.window.find())
        self.window.enter(repeat=True)
        self.window.enter()
        self.assertEqual(self.window._post.call_args_list, [
            call(1, WM_KEYDOWN, VK_RETURN, 0x40000001),
            call(1, WM_KEYUP, VK_RETURN, 0xC0000001),
            call(1, WM_KEYDOWN, VK_RETURN, 1),
            call(1, WM_KEYUP, VK_RETURN, 0xC0000001),
        ])

    def desktop(self):
        window = self.window
        self.assertTrue(window.find())
        window.client_extent = lambda: (640, 360)
        window._get_dc = Mock(return_value=9)
        window._release_dc = Mock()
        window._client_to_screen = lambda hwnd, point: True
        window._window_at = lambda point: 1
        window._to_physical = lambda hwnd, point: True
        window._pixel = Mock(side_effect=AssertionError("Unexpected point-by-point desktop read"))
        window._pt_visible = Mock(return_value=True)
        window._create_dc = Mock(return_value=10)
        window._create_bitmap = Mock(return_value=11)
        window._select = Mock(return_value=12)
        window._bit_blt = Mock(return_value=True)
        window._get_dibits = Mock(return_value=1)
        window._delete = Mock()
        window._delete_dc = Mock()
        return window

    def test_desktop_sampling_checks_visibility_before_dpi_conversion(self):
        def transform(point, x, y):
            p = c.cast(point, c.POINTER(w.POINT)).contents
            p.x, p.y = x, y
            return True

        def read(screen, bitmap, start, rows, buffer, info, usage):
            buffer[:] = bytes([51, 34, 17, 0])
            return 1

        window = self.desktop()
        window._client_to_screen = lambda hwnd, point: transform(point, 200, 120)
        window._window_at = lambda p: 1 if (p.x, p.y) == (200, 120) else 2
        window._to_physical = lambda hwnd, point: transform(point, 300, 180)
        window._get_dibits.side_effect = read
        self.assertEqual(window.desktop_pixels(points=[(80, 40)]),
                         [{"client": [80, 40], "screen": [300, 180], "rgb": [17, 34, 51]}])
        window._pt_visible.assert_called_once_with(9, 300, 180)
        window._window_at = lambda p: 2
        self.assertIsNone(window.desktop_pixels(points=[(80, 40)]))
        self.assertEqual(window._bit_blt.call_count, 1)
        self.assertEqual(window._release_dc.call_args_list, [call(None, 9), call(None, 9)])

    def test_desktop_uses_one_physical_rectangle_in_request_order(self):
        def translate(hwnd, point):
            p = c.cast(point, c.POINTER(w.POINT)).contents
            p.x -= 100
            return True

        def read(screen, bitmap, start, rows, buffer, info, usage):
            self.assertEqual((screen, bitmap, start, rows), (9, 11, 0, 2))
            header = c.cast(info, c.POINTER(BitmapInfoHeader)).contents
            self.assertEqual((header.width, header.height, header.bit_count), (3, -2, 32))
            window._select.assert_called_with(10, 12)
            for i in range(6):
                buffer[i * 4:i * 4 + 4] = bytes([30 + i, 20 + i, 10 + i, 99])
            return rows

        window = self.desktop()
        window._to_physical = translate
        window._get_dibits.side_effect = read
        samples = window.desktop_pixels([(81, 40)], points=[(82, 41), (80, 40), (82, 41)])
        self.assertEqual(samples, [
            {"client": [82, 41], "screen": [-18, 41], "rgb": [15, 25, 35]},
            {"client": [80, 40], "screen": [-20, 40], "rgb": [10, 20, 30]},
            {"client": [82, 41], "screen": [-18, 41], "rgb": [15, 25, 35]},
            {"client": [81, 40], "screen": [-19, 40], "rgb": [11, 21, 31]},
        ])
        window._get_dc.assert_called_once_with(None)
        # Copy from the screen DC with SRCCOPY and include layered windows (CAPTUREBLT).
        window._bit_blt.assert_called_once_with(10, 0, 0, 3, 2, 9, -20, 40, 0x40CC0020)
        self.assertEqual(window._get_dibits.call_count, 1)

    def test_desktop_rejects_an_obscured_or_clipped_last_point(self):
        window = self.desktop()
        window._window_at = Mock(side_effect=[1, 2, 1, 1])
        window._pt_visible.side_effect = [True, True, False]
        for _ in range(2):
            self.assertIsNone(window.desktop_pixels(points=[(12, 12), (16, 16)]))
        window._bit_blt.assert_not_called()
        self.assertEqual(window._release_dc.call_count, 2)

    def test_desktop_releases_resources_after_failed_copy_or_short_read(self):
        window = self.desktop()
        window._bit_blt.side_effect = [False, True, True]
        window._get_dibits.side_effect = [1, 2]
        points = [(10, 9), (11, 10)]
        self.assertIsNone(window.desktop_pixels(points=points))
        window._get_dibits.assert_not_called()
        self.assertIsNone(window.desktop_pixels(points=points))
        self.assertEqual(len(window.desktop_pixels(points=points)), 2)
        self.assertEqual(window._select.call_args_list, [call(10, 11), call(10, 12)] * 3)
        self.assertEqual(window._delete.call_args_list, [call(11)] * 3)
        self.assertEqual(window._delete_dc.call_args_list, [call(10)] * 3)
        self.assertEqual(window._release_dc.call_args_list, [call(None, 9)] * 3)


class WindowDriverTests(unittest.TestCase):
    def test_incomplete_record_waits_for_newline(self):
        stream = io.BytesIO(b'notice\nTEST {"event":"frame","name":"\xc3')
        driver = WindowDriver(Mock(), stream, Mock(), "TEST ",
                              frame_event="frame", frames_per_action=1, poll_interval=0)
        driver.collect()
        self.assertEqual(driver.lines, ["notice"])
        self.assertFalse(driver.records)
        offset = stream.tell()
        stream.seek(0, 2)
        stream.write(b'\xa9"}\n')
        stream.seek(offset)
        driver.collect()
        self.assertEqual(driver.event("frame")["name"], "\u00e9")
        self.assertEqual(len(driver.records), 1)

    def test_separate_edges_wait_for_new_frames(self):
        stream = io.BytesIO(b'TEST {"event":"control","name":"button","rect":[1,2,9,12]}\n')
        window = Mock()
        driver = WindowDriver(Mock(), stream, window, "TEST ",
                              frame_event="frame", frames_per_action=2, poll_interval=0)
        driver.wait_frames = Mock(side_effect=lambda *_: driver.records.extend([{"event": "frame"}] * 2))
        start = driver.click("button", separate_edges=True)
        self.assertEqual(start, 3)
        self.assertEqual(window.mock_calls, [call.wheel(5, 7, delta=0), call.press(5, 7), call.release(5, 7)])
        self.assertEqual([args[0][0] for args in driver.wait_frames.call_args_list], [1, 3, 5])


class WindowRunnerTests(unittest.TestCase):
    def check_runners(self, app, names):
        with tempfile.TemporaryDirectory() as temp:
            root = Path(temp) / "source tree"
            # Copy only source scripts, with neither cached bytecode nor other app tests.
            for directory in {"tools", "apps/viewer/tests", f"apps/{app}/tests"}:
                target = root / directory
                target.mkdir(parents=True)
                for source in (ROOT / directory).glob("*.py"):
                    shutil.copyfile(source, target / source.name)
            for name in names:
                with self.subTest(runner=name):
                    script = root / "apps" / app / "tests" / name
                    result = subprocess.run([sys.executable, "-B", "-E", "-S", script, "--help"],
                                            cwd=temp, capture_output=True, timeout=15)
                    self.assertEqual(result.returncode, 0, result.stderr.decode(errors="replace"))
                    self.assertIn(b"--help", result.stdout)

    def test_viewer(self):
        self.check_runners("viewer", ("run_window_check.py", "run_courtyard_capture.py", "run_measurement.py"))

    @unittest.skipUnless(sys.platform == "win32", "Hub uses Win32 console APIs")
    def test_hub(self):
        self.check_runners("hub", ("run_handoff.py", "run_console.py", "run_profile_handoff.py"))
