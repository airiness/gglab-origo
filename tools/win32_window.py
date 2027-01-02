"""Drive a child process's Win32 window without activating it."""

from contextlib import contextmanager
import ctypes as c
from ctypes import wintypes as w
import uuid


WM_SETFOCUS = 0x0007
WM_KILLFOCUS = 0x0008
WM_CLOSE = 0x0010
WM_QUIT = 0x0012
WM_KEYDOWN = 0x0100
WM_KEYUP = 0x0101
WM_CHAR = 0x0102
WM_MOUSEMOVE = 0x0200
WM_LBUTTONDOWN = 0x0201
WM_LBUTTONUP = 0x0202
WM_RBUTTONDOWN = 0x0204
WM_RBUTTONUP = 0x0205
WM_MBUTTONDOWN = 0x0207
WM_MBUTTONUP = 0x0208
WM_MOUSEWHEEL = 0x020A
VK_RETURN = 0x0D
VK_ESCAPE = 0x1B
MK_LBUTTON = 0x0001
MK_RBUTTON = 0x0002
MK_MBUTTON = 0x0010
SRCCOPY = 0x00CC0020
CAPTUREBLT = 0x40000000
PW_CLIENTONLY = 1
PW_RENDERFULLCONTENT = 2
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


@contextmanager
def private_desktop():
    """Attach the driver thread to a temporary desktop without switching the user's input."""
    user32 = c.WinDLL("user32", use_last_error=True)
    kernel = c.WinDLL("kernel32", use_last_error=True)
    current = bind(kernel, "GetCurrentThreadId", w.DWORD)
    desktop = bind(user32, "GetThreadDesktop", w.HANDLE, w.DWORD)
    create = bind(user32, "CreateDesktopW", w.HANDLE, w.LPCWSTR, w.LPCWSTR, w.LPVOID,
                  w.DWORD, w.DWORD, w.LPVOID)
    attach = bind(user32, "SetThreadDesktop", w.BOOL, w.HANDLE)
    close = bind(user32, "CloseDesktop", w.BOOL, w.HANDLE)
    original = desktop(current())
    check(original, "GetThreadDesktop")
    name = "OrigoRhiTest-" + uuid.uuid4().hex
    # DESKTOP_READOBJECTS, CREATEWINDOW, CREATEMENU, ENUMERATE and WRITEOBJECTS.
    access = 0x0001 | 0x0002 | 0x0004 | 0x0040 | 0x0080
    handle = create(name, None, None, 0, access, None)
    check(handle, "CreateDesktopW")
    try:
        check(attach(handle), "SetThreadDesktop (test)")
        try:
            yield name
        finally:
            check(attach(original), "SetThreadDesktop (restore)")
    finally:
        check(close(handle), "CloseDesktop")


class BitmapInfoHeader(c.Structure):
    _fields_ = [("size", w.DWORD), ("width", w.LONG), ("height", w.LONG),
                ("planes", w.WORD), ("bit_count", w.WORD), ("compression", w.DWORD),
                ("image_size", w.DWORD), ("x_pixels_per_meter", w.LONG),
                ("y_pixels_per_meter", w.LONG), ("colors_used", w.DWORD),
                ("colors_important", w.DWORD)]


class Win32Window:
    def __init__(self, pid, window_class):
        user32 = c.WinDLL("user32", use_last_error=True)
        self._pid = pid
        self._window_class = window_class
        self._hwnd = None
        self._visit = c.WINFUNCTYPE(w.BOOL, w.HWND, w.LPARAM)
        enum = bind(user32, "EnumWindows", w.BOOL, self._visit, w.LPARAM)

        def enumerate_windows(callback, param):
            # An empty private desktop returns zero without setting an error during startup.
            c.set_last_error(0)
            return enum(callback, param) or c.get_last_error() == 0

        self._enum = enumerate_windows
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
        self._to_physical = bind(user32, "LogicalToPhysicalPointForPerMonitorDPI", w.BOOL,
                                 w.HWND, c.POINTER(w.POINT))
        self._window_at = bind(user32, "WindowFromPoint", w.HWND, w.POINT)
        self._get_dc = bind(user32, "GetDC", w.HDC, w.HWND)
        self._release_dc = bind(user32, "ReleaseDC", c.c_int, w.HWND, w.HDC)
        gdi32 = c.WinDLL("gdi32", use_last_error=True)
        self._pt_visible = bind(gdi32, "PtVisible", w.BOOL, w.HDC, c.c_int, c.c_int)
        self._bit_blt = bind(gdi32, "BitBlt", w.BOOL, w.HDC, c.c_int, c.c_int, c.c_int, c.c_int,
                             w.HDC, c.c_int, c.c_int, w.DWORD)
        self._print = bind(user32, "PrintWindow", w.BOOL, w.HWND, w.HDC, w.UINT)
        self._create_dc = bind(gdi32, "CreateCompatibleDC", w.HDC, w.HDC)
        self._create_bitmap = bind(gdi32, "CreateCompatibleBitmap", w.HBITMAP, w.HDC, c.c_int, c.c_int)
        self._select = bind(gdi32, "SelectObject", w.HANDLE, w.HDC, w.HANDLE)
        self._delete = bind(gdi32, "DeleteObject", w.BOOL, w.HANDLE)
        self._delete_dc = bind(gdi32, "DeleteDC", w.BOOL, w.HDC)
        self._get_dibits = bind(gdi32, "GetDIBits", c.c_int, w.HDC, w.HBITMAP,
                               w.UINT, w.UINT, c.c_void_p, c.POINTER(BitmapInfoHeader), w.UINT)

    def _matches(self, hwnd):
        owner = w.DWORD()
        if not self._owner(hwnd, c.byref(owner)) or owner.value != self._pid:
            return False
        # Leave room for one extra character so a longer class cannot match by truncation.
        name = c.create_unicode_buffer(len(self._window_class) + 2)
        return bool(self._class(hwnd, name, len(name))) and name.value == self._window_class

    def find(self):
        if self._hwnd and self._matches(self._hwnd) and self._visible(self._hwnd):
            return True
        self._hwnd = None

        @self._visit
        def visit(hwnd, _):
            if self._matches(hwnd) and self._visible(hwnd):
                self._hwnd = hwnd
            return True

        check(self._enum(visit, 0), "EnumWindows")
        return self._hwnd is not None

    def handle(self):
        if not self._hwnd or not self._matches(self._hwnd):
            raise OSError(f"Expected {self._window_class} in child process {self._pid}")
        return self._hwnd

    def thread_id(self):
        thread = self._owner(self.handle(), None)
        check(thread, "GetWindowThreadProcessId")
        return thread

    def outer_rect(self):
        rect = w.RECT()
        check(self._outer_rect(self.handle(), c.byref(rect)), "GetWindowRect")
        return rect

    def is_foreground(self):
        return self._foreground() == self.handle()

    def is_minimized(self):
        return bool(self._iconic(self.handle()))

    def client_extent(self):
        rect = w.RECT()
        check(self._client_rect(self.handle(), c.byref(rect)), "GetClientRect")
        return rect.right - rect.left, rect.bottom - rect.top

    def resize(self, width, height):
        rect = self.outer_rect()
        client_width, client_height = self.client_extent()
        outer_width = width + rect.right - rect.left - client_width
        outer_height = height + rect.bottom - rect.top - client_height
        flags = SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_ASYNCWINDOWPOS
        check(self._move(self.handle(), None, 0, 0, outer_width, outer_height, flags), "SetWindowPos")

    def minimize(self):
        check(self._show(self.handle(), SW_SHOWMINNOACTIVE), "ShowWindowAsync (minimize)")

    def restore(self):
        check(self._show(self.handle(), SW_SHOWNOACTIVATE), "ShowWindowAsync (restore)")

    def post(self, message, wparam, lparam):
        check(self._post(self.handle(), message, wparam, lparam), f"PostMessageW ({message:#x})")

    def close(self):
        self.post(WM_CLOSE, 0, 0)

    def enter(self, repeat=False):
        # One keystroke, with the previous state in bit 30 and the transition in bit 31.
        previously_down, released = 1 << 30, 1 << 31
        self.post(WM_KEYDOWN, VK_RETURN, 1 | (previously_down if repeat else 0))
        self.post(WM_KEYUP, VK_RETURN, 1 | previously_down | released)

    def escape(self):
        self.post(WM_KEYDOWN, VK_ESCAPE, 1)

    def type_number(self, number):
        for digit in str(number):
            self.post(WM_CHAR, ord(digit), 1)
        self.enter()

    @staticmethod
    def position(x, y):
        return (x & 0xFFFF) | ((y & 0xFFFF) << 16)

    def press(self, x, y, *, right=False):
        self.post(WM_RBUTTONDOWN if right else WM_LBUTTONDOWN,
                  MK_RBUTTON if right else MK_LBUTTON, self.position(x, y))

    def release(self, x, y, *, right=False):
        self.post(WM_RBUTTONUP if right else WM_LBUTTONUP, 0, self.position(x, y))

    def move_pointer(self, x, y, buttons=0):
        self.post(WM_MOUSEMOVE, buttons, self.position(x, y))

    def click(self, x, y):
        self.press(x, y)
        self.release(x, y)

    def drag(self, start, end, pan=False):
        down, up, button = ((WM_MBUTTONDOWN, WM_MBUTTONUP, MK_MBUTTON) if pan else
                            (WM_LBUTTONDOWN, WM_LBUTTONUP, MK_LBUTTON))
        self.post(down, button, self.position(*start))
        self.move_pointer(*end, buttons=button)
        self.post(up, 0, self.position(*end))

    def wheel(self, x, y, delta=120):
        point = w.POINT(x, y)
        check(self._client_to_screen(self.handle(), c.byref(point)), "ClientToScreen (wheel)")
        self.post(WM_MOUSEWHEEL, delta << 16, self.position(point.x, point.y))

    def expose_for_sampling(self):
        flags = SWP_NOSIZE | SWP_NOMOVE | SWP_NOACTIVATE | SWP_ASYNCWINDOWPOS
        check(self._move(self.handle(), HWND_TOPMOST, 0, 0, 0, 0, flags),
              "SetWindowPos (desktop sampling)")

    def desktop_pixels(self, extra_points=(), *, points=None):
        """Read visible client points from the composed desktop."""
        hwnd = self.handle()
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
                # Keep hit testing in logical coordinates. The desktop DC uses physical pixels.
                check(self._to_physical(hwnd, c.byref(point)), "LogicalToPhysicalPointForPerMonitorDPI")
                # BitBlt clips only the destination. Reject unreadable source points explicitly.
                if not self._pt_visible(dc, point.x, point.y):
                    return None
                samples.append({"client": [x, y], "screen": [point.x, point.y]})
            if not samples:
                return []

            # Read the composed desktop once, including layered windows. Keep the caller's order.
            xs, ys = zip(*(sample["screen"] for sample in samples))
            left, top = min(xs), min(ys)
            width, height = max(xs) - left + 1, max(ys) - top + 1
            bgrx = self._desktop_region(dc, left, top, width, height)
            if bgrx is None:
                return None
            for sample in samples:
                x, y = sample["screen"]
                offset = ((y - top) * width + x - left) * 4
                sample["rgb"] = list(bgrx[offset:offset + 3][::-1])
            return samples
        finally:
            self._release_dc(None, dc)

    def _desktop_region(self, screen, left, top, width, height):
        dc = self._create_dc(screen)
        check(dc, "CreateCompatibleDC")
        bitmap = previous = None
        try:
            bitmap = self._create_bitmap(screen, width, height)
            check(bitmap, "CreateCompatibleBitmap")
            previous = self._select(dc, bitmap)
            check(previous, "SelectObject")
            if not self._bit_blt(dc, 0, 0, width, height, screen, left, top, SRCCOPY | CAPTUREBLT):
                return None
            check(self._select(dc, previous), "SelectObject (restore)")
            previous = None
            info = BitmapInfoHeader(c.sizeof(BitmapInfoHeader), width, -height, 1, 32)
            buffer = c.create_string_buffer(width * height * 4)
            if self._get_dibits(screen, bitmap, 0, height, buffer, c.byref(info), 0) != height:
                return None
            return buffer
        finally:
            if previous:
                self._select(dc, previous)
            if bitmap:
                self._delete(bitmap)
            self._delete_dc(dc)

    def capture_rgb(self):
        hwnd = self.handle()
        width, height = self.client_extent()
        screen = self._get_dc(None)
        check(screen, "GetDC")
        dc, bitmap, previous = None, None, None
        try:
            dc = self._create_dc(screen)
            check(dc, "CreateCompatibleDC")
            bitmap = self._create_bitmap(screen, width, height)
            check(bitmap, "CreateCompatibleBitmap")
            previous = self._select(dc, bitmap)
            check(previous, "SelectObject")
            # PW_CLIENTONLY | PW_RENDERFULLCONTENT captures the GPU-backed window even
            # when another window covers it, unlike GetPixel on the screen DC.
            if not self._print(hwnd, dc, PW_CLIENTONLY | PW_RENDERFULLCONTENT):
                return None
            # GetDIBits requires a bitmap that is not selected into a device context. Request
            # top-down, tightly packed BGRX rows and discard the undefined fourth byte.
            check(self._select(dc, previous), "SelectObject (restore)")
            previous = None
            info = BitmapInfoHeader(c.sizeof(BitmapInfoHeader), width, -height, 1, 32)
            buffer = c.create_string_buffer(width * height * 4)
            if self._get_dibits(screen, bitmap, 0, height, buffer, c.byref(info), 0) != height:
                return None
            bgrx = buffer.raw
            rgb = bytearray(width * height * 3)
            rgb[0::3], rgb[1::3], rgb[2::3] = bgrx[2::4], bgrx[1::4], bgrx[0::4]
            return (width, height), bytes(rgb)
        finally:
            if previous:
                self._select(dc, previous)
            if bitmap:
                self._delete(bitmap)
            if dc:
                self._delete_dc(dc)
            self._release_dc(None, screen)

    def sample_pixels(self, points):
        capture = self.capture_rgb()
        if not capture:
            return None
        (width, height), rgb = capture
        if any(not (0 <= x < width and 0 <= y < height) for x, y in points):
            return None
        samples = []
        for x, y in points:
            offset = 3 * (y * width + x)
            samples.append({"client": [x, y], "rgb": list(rgb[offset:offset + 3])})
        return samples
