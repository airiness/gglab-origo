"""Drive the sandbox's top-level window without activating it."""

import ctypes as c
from ctypes import wintypes as w


WINDOW_CLASS = "OrigoSandboxWindow"
WM_CLOSE = 0x0010
WM_LBUTTONDOWN = 0x0201
WM_LBUTTONUP = 0x0202
MK_LBUTTON = 0x0001
SW_SHOWNOACTIVATE = 4
SW_SHOWMINNOACTIVE = 7
SWP_NOSIZE = 0x0001
SWP_NOMOVE = 0x0002
SWP_NOZORDER = 0x0004
SWP_NOACTIVATE = 0x0010
SWP_ASYNCWINDOWPOS = 0x4000
HWND_TOPMOST = w.HWND(-1)


def bind(dll, name, result, *args):
    function = getattr(dll, name)
    function.restype = result
    function.argtypes = args
    return function


def check(result, operation):
    if not result:
        raise OSError(f"{operation}: Win32 error {c.get_last_error()}")


class SandboxWindow:
    def __init__(self, pid, window_class=WINDOW_CLASS):
        user32 = c.WinDLL("user32", use_last_error=True)
        self._pid = pid
        self._window_class = window_class
        self._hwnd = None
        self._visit = c.WINFUNCTYPE(w.BOOL, w.HWND, w.LPARAM)
        self._enum = bind(user32, "EnumWindows", w.BOOL, self._visit, w.LPARAM)
        self._owner = bind(user32, "GetWindowThreadProcessId", w.DWORD, w.HWND, c.POINTER(w.DWORD))
        self._class = bind(user32, "GetClassNameW", c.c_int, w.HWND, w.LPWSTR, c.c_int)
        self._visible = bind(user32, "IsWindowVisible", w.BOOL, w.HWND)
        self._iconic = bind(user32, "IsIconic", w.BOOL, w.HWND)
        self._foreground = bind(user32, "GetForegroundWindow", w.HWND)
        self._client_rect = bind(user32, "GetClientRect", w.BOOL, w.HWND, c.POINTER(w.RECT))
        self._outer_rect = bind(user32, "GetWindowRect", w.BOOL, w.HWND, c.POINTER(w.RECT))
        self._move = bind(user32, "SetWindowPos", w.BOOL, w.HWND, w.HWND, c.c_int, c.c_int, c.c_int, c.c_int, w.UINT)
        self._show = bind(user32, "ShowWindowAsync", w.BOOL, w.HWND, c.c_int)
        self._post = bind(user32, "PostMessageW", w.BOOL, w.HWND, w.UINT, w.WPARAM, w.LPARAM)
        self._client_to_screen = bind(user32, "ClientToScreen", w.BOOL, w.HWND, c.POINTER(w.POINT))
        self._window_at = bind(user32, "WindowFromPoint", w.HWND, w.POINT)
        self._get_dc = bind(user32, "GetDC", w.HDC, w.HWND)
        self._release_dc = bind(user32, "ReleaseDC", c.c_int, w.HWND, w.HDC)
        self._pixel = bind(c.WinDLL("gdi32"), "GetPixel", w.DWORD, w.HDC, c.c_int, c.c_int)

    def _is_owned(self, hwnd):
        owner = w.DWORD()
        return bool(self._owner(hwnd, c.byref(owner))) and owner.value == self._pid

    def find(self):
        if self._hwnd:
            return True
        name = c.create_unicode_buffer(len(self._window_class) + 2)

        @self._visit
        def visit(hwnd, _):
            if (self._is_owned(hwnd) and self._visible(hwnd) and
                    self._class(hwnd, name, len(name)) and name.value == self._window_class):
                self._hwnd = hwnd
            return True

        check(self._enum(visit, 0), "EnumWindows")
        return self._hwnd is not None

    def _handle(self):
        if not self._hwnd or not self._is_owned(self._hwnd):
            raise OSError("Sandbox window no longer belongs to the child process")
        return self._hwnd

    def is_foreground(self):
        return self._foreground() == self._handle()

    def is_minimized(self):
        return bool(self._iconic(self._handle()))

    def client_extent(self):
        rect = w.RECT()
        check(self._client_rect(self._handle(), c.byref(rect)), "GetClientRect")
        return rect.right - rect.left, rect.bottom - rect.top

    def resize(self, width, height):
        rect = w.RECT()
        hwnd = self._handle()
        check(self._outer_rect(hwnd, c.byref(rect)), "GetWindowRect")
        client_width, client_height = self.client_extent()
        outer_width = width + rect.right - rect.left - client_width
        outer_height = height + rect.bottom - rect.top - client_height
        flags = SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_ASYNCWINDOWPOS
        check(self._move(hwnd, None, 0, 0, outer_width, outer_height, flags), "SetWindowPos")

    def minimize(self):
        check(self._show(self._handle(), SW_SHOWMINNOACTIVE), "ShowWindowAsync (minimize)")

    def restore(self):
        check(self._show(self._handle(), SW_SHOWNOACTIVATE), "ShowWindowAsync (restore)")

    def close(self):
        check(self._post(self._handle(), WM_CLOSE, 0, 0), "PostMessageW (WM_CLOSE)")

    def click(self, x, y):
        hwnd = self._handle()
        position = x | (y << 16)
        check(self._post(hwnd, WM_LBUTTONDOWN, MK_LBUTTON, position), "PostMessageW (WM_LBUTTONDOWN)")
        check(self._post(hwnd, WM_LBUTTONUP, 0, position), "PostMessageW (WM_LBUTTONUP)")

    def expose_for_sampling(self):
        flags = SWP_NOSIZE | SWP_NOMOVE | SWP_NOACTIVATE | SWP_ASYNCWINDOWPOS
        check(self._move(self._handle(), HWND_TOPMOST, 0, 0, 0, 0, flags),
              "SetWindowPos (desktop sampling)")

    def desktop_pixels(self, extra_points=(), *, points=None):
        """Read visible client points from the composed desktop."""
        hwnd = self._handle()
        width, height = self.client_extent()
        dc = self._get_dc(None)
        check(dc, "GetDC (desktop)")
        try:
            samples = []
            if points is None:
                points = [(x * width // 4, y * height // 4)
                          for x, y in ((1, 1), (1, 3), (2, 2), (3, 1), (3, 3))]
            for x, y in [*points, *extra_points]:
                point = w.POINT(x, y)
                check(self._client_to_screen(hwnd, c.byref(point)), "ClientToScreen")
                if self._window_at(point) != hwnd:
                    return None
                color = self._pixel(dc, point.x, point.y)
                if color == 0xFFFFFFFF:
                    return None
                samples.append({"client": [x, y], "screen": [point.x, point.y],
                                "rgb": [color & 255, (color >> 8) & 255, (color >> 16) & 255]})
            return samples
        finally:
            self._release_dc(None, dc)
