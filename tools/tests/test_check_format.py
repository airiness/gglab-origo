"""Test Slang discovery and child process behavior without requiring a Slang installation."""

import ctypes
import os
import subprocess
import sys
import time
import unittest
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path
from tempfile import TemporaryDirectory
from unittest.mock import patch

from tools import check_format


class SlangDiscoveryTests(unittest.TestCase):
    def setUp(self):
        folder = TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        self.root = Path(folder.name).resolve()
        (self.root / "cmake").mkdir()
        (self.root / "cmake/Slang.cmake").write_text(
            'set(ORIGO_SLANG_VERSION "1.2.3")\n', encoding="utf-8"
        )
        suffix = ".exe" if os.name == "nt" else ""
        self.server = self.root / "tool pair" / f"slangd{suffix}"
        self.compiler = self.server.with_name(f"slangc{suffix}")
        self.server.parent.mkdir()
        self.server.touch()
        self.compiler.touch()
        for change in (patch.object(check_format, "ROOT", self.root),
                       patch.dict(os.environ, ORIGO_SLANGD=str(self.server))):
            change.start()
            self.addCleanup(change.stop)

    def test_override_requires_the_pair(self):
        with patch.object(check_format, "_probe_version") as probe:
            for path in (self.server, self.compiler):
                with self.subTest(missing=path):
                    path.unlink()
                    with self.assertRaises(RuntimeError) as error:
                        check_format.find_slangd()
                    self.assertIn(str(path), str(error.exception))
                    path.touch()
            probe.assert_not_called()

    def test_exact_pin_and_recovery(self):
        with patch.object(check_format, "_probe_version") as probe:
            for output in ("", "1.2.30", "1.2.3\nwarning"):
                probe.return_value = output
                with self.assertRaises(RuntimeError) as error:
                    check_format.find_slangd()
                self.assertIn(str(self.compiler), str(error.exception))
                self.assertIn("1.2.3", str(error.exception))
            probe.return_value = "1.2.3"
            self.assertEqual(check_format.find_slangd(), (self.server, "1.2.3"))
            probe.assert_called_with([self.compiler, "-version"], 10)

    def test_failed_probe_stops_discovery(self):
        # A failing tool on PATH must not silently select a second installation.
        os.environ.pop("ORIGO_SLANGD")
        cache = self.root / "build/local/_deps/origo_slang-src/bin"
        cache.mkdir(parents=True)
        for path in (self.server, self.compiler):
            (cache / path.name).touch()
        with patch.object(check_format.shutil, "which", return_value=str(self.server)), \
                patch.object(check_format, "_probe_version") as probe:
            probe.side_effect = [RuntimeError("failed launch"), "1.2.3"]
            with self.assertRaisesRegex(RuntimeError, "failed launch"):
                check_format.find_slangd()
            probe.assert_called_once()
            probe.side_effect = ["wrong version", "1.2.3"]
            self.assertEqual(check_format.find_slangd(), (cache / self.server.name, "1.2.3"))


def probe_python(program, *args, timeout=10):
    return check_format._probe_version([sys.executable, "-I", "-S", "-c", program, *args], timeout)


class VersionProcessTests(unittest.TestCase):
    def test_passes_arguments_and_reads_stderr(self):
        value = "version & path with spaces"
        program = "import sys; print(sys.argv[1], file=sys.stderr)"
        self.assertEqual(probe_python(program, value), value)

    def test_timeout_and_recovery(self):
        error = RuntimeError if sys.platform == "win32" else subprocess.TimeoutExpired
        with self.assertRaisesRegex(error, "timed out after 1.5 seconds") as failure:
            probe_python(
                "import sys,time; print('before timeout', file=sys.stderr, flush=True); time.sleep(20)",
                timeout=1.5,
            )
        if sys.platform == "win32":
            self.assertIn("before timeout", str(failure.exception))
        self.assertEqual(probe_python("print('ready')"), "ready")

    @unittest.skipUnless(sys.platform == "win32", "Windows job lifetime")
    def test_helper_timeout_reaps_compiler_and_keeps_output(self):
        import _winapi

        # Make the outer timeout win without delaying a real compiler launch.
        run = subprocess.run

        def short_deadline(*args, **kwargs):
            kwargs["timeout"] = 2
            return run(*args, **kwargs)

        program = """
import os, sys, time
from pathlib import Path
print("partial diagnostic", file=sys.stderr, flush=True)
Path(sys.argv[1], str(os.getpid())).touch()
time.sleep(10)
"""
        with TemporaryDirectory() as folder, ThreadPoolExecutor(max_workers=1) as pool:
            with patch.object(subprocess, "run", short_deadline):
                task = pool.submit(probe_python, program, folder)
                deadline = time.monotonic() + 5
                while not (marker := next(Path(folder).iterdir(), None)):
                    self.assertLess(time.monotonic(), deadline, "compiler did not start")
                    self.assertFalse(task.done(), "compiler did not start before the helper timeout")
                    time.sleep(0.01)
                process = _winapi.OpenProcess(_winapi.SYNCHRONIZE, False, int(marker.name))
                try:
                    with self.assertRaisesRegex(RuntimeError, "probe helper timed out") as failure:
                        task.result(timeout=5)
                    self.assertEqual(_winapi.WaitForSingleObject(process, 1000), _winapi.WAIT_OBJECT_0)
                    self.assertIn("partial diagnostic", str(failure.exception))
                finally:
                    _winapi.CloseHandle(process)
        self.assertEqual(probe_python("print('ready')"), "ready")

    @unittest.skipUnless(sys.platform == "win32", "Windows job setup")
    def test_job_setup_failure_prevents_launch(self):
        with TemporaryDirectory() as folder:
            wrapper = Path(folder) / "helper.py"
            marker = Path(folder) / "started"
            wrapper.write_text(f"""
import runpy
def deny(kernel):
    raise PermissionError("job assignment denied")
_windows_probe = runpy.run_path({check_format.__file__!r})["_windows_probe"]
_windows_probe.__globals__["_join_probe_job"] = deny
""", encoding="utf-8")
            with patch.object(check_format, "__file__", str(wrapper)):
                with self.assertRaisesRegex(RuntimeError, "job assignment denied") as failure:
                    probe_python("import sys; from pathlib import Path; Path(sys.argv[1]).touch()", marker)
            self.assertIn(sys.executable, str(failure.exception))
            self.assertFalse(marker.exists())

    @unittest.skipUnless(sys.platform == "win32", "Windows error modes")
    def test_only_probe_children_inherit_dialog_suppression(self):
        get_mode = ctypes.WinDLL("kernel32").GetErrorMode
        before = get_mode()
        required = 0x0001 | 0x0002 | 0x8000
        # Keep two harmless probes alive while an unrelated child reads the parent's mode.
        program = """
import ctypes, sys, time
from pathlib import Path
Path(sys.argv[1]).touch()
while not Path(sys.argv[2]).exists():
    time.sleep(0.01)
print(ctypes.WinDLL("kernel32").GetErrorMode())
"""
        with TemporaryDirectory() as folder, ThreadPoolExecutor(max_workers=2) as pool:
            markers = [Path(folder) / f"ready {i}" for i in range(2)]
            release = Path(folder) / "release"
            tasks = [pool.submit(probe_python, program, marker, release) for marker in markers]
            try:
                deadline = time.monotonic() + 5
                while not all(marker.exists() for marker in markers):
                    self.assertLess(time.monotonic(), deadline, "probe children did not start")
                    time.sleep(0.01)
                self.assertEqual(get_mode(), before)
                other = subprocess.check_output([
                    sys.executable, "-I", "-S", "-c",
                    "import ctypes; print(ctypes.WinDLL('kernel32').GetErrorMode())",
                ], timeout=5)
                self.assertEqual(int(other), before)
            finally:
                release.touch()
            for task in tasks:
                self.assertEqual(int(task.result()), before | required)
        self.assertEqual(get_mode(), before)

    @unittest.skipUnless(sys.platform == "win32", "Windows process status")
    def test_reports_initialization_status_without_a_loader_failure(self):
        # Exit explicitly. Breaking a real DLL could show an interactive system dialog.
        program = """
import ctypes, sys
print("fixture diagnostic", file=sys.stderr, flush=True)
ctypes.WinDLL("kernel32").ExitProcess(0xC0000142)
"""
        with self.assertRaises(RuntimeError) as error:
            probe_python(program)
        for text in (sys.executable, "3221225794", "0xC0000142", "fixture diagnostic"):
            self.assertIn(text, str(error.exception))

    @unittest.skipUnless(sys.platform == "win32", "Windows process startup")
    def test_missing_executable(self):
        with TemporaryDirectory() as folder:
            missing = Path(folder) / "missing compiler.exe"
            with self.assertRaisesRegex(RuntimeError, "could not start compiler") as error:
                check_format._probe_version([missing, "-version"], 10)
            self.assertIn(str(missing), str(error.exception))
