"""Exercise Console tasks and reentry on a Windows desktop with a private console."""

import argparse
import ctypes as c
from ctypes import wintypes as w
import msvcrt
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import time

from run_handoff import click_control, is_window, post_thread, require
from tools.win32_window import WM_QUIT, Win32Window, check


class Key(c.Structure):
    _fields_ = [("down", w.BOOL), ("count", w.WORD), ("vk", w.WORD),
                ("scan", w.WORD), ("char", w.WCHAR), ("state", w.DWORD)]


class Record(c.Structure):
    _fields_ = [("kind", w.WORD), ("key", Key)]


kernel = c.WinDLL("kernel32", use_last_error=True)


def private_console(*pids):
    processes = (w.DWORD * 8)()
    count = kernel.GetConsoleProcessList(processes, len(processes))
    require(count == len(pids) and set(processes[:count]) == set(pids),
            "Refusing input outside the isolated test console")


def mode(handle):
    flags = w.DWORD()
    check(kernel.GetConsoleMode(handle, c.byref(flags)), "GetConsoleMode")
    return flags.value


def type_keys(handle, text):
    records = (Record * len(text))()
    for index, char in enumerate(text):
        ctrl = char == "\x03"
        key = Key(True, 1, ord("C" if ctrl else char.upper()), 0, char, 8 if ctrl else 0)
        records[index] = Record(1, key)
    written = w.DWORD()
    check(kernel.WriteConsoleInputW(handle, records, len(records), c.byref(written)),
          "WriteConsoleInputW")
    require(written.value == len(records), "Incomplete console input")


def drive(child, handle, original, log, backend):
    def wait(predicate, label):
        end = time.monotonic() + 20
        while not predicate(log.read_text(errors="replace")):
            if child.poll() is not None or time.monotonic() >= end:
                raise RuntimeError(f"Waiting for {label}, exit={child.poll()}, see {log}")
            time.sleep(0.05)

    def hub(number):
        window = Win32Window(child.pid, "OrigoHubWindow")
        marker = f"Hub run {number} begin Hub"
        # The first presented frame can precede completion of ImGui focus setup.
        wait(lambda text: text.partition(marker)[2].count("passes 2") >= 5 and window.find(), marker)
        require(mode(handle) == original, "Console input mode leaked into Hub")
        return window

    window = hub(1)
    owner = window.thread_id()
    for number, (task, command) in enumerate((
            ("list", None),
            ("interactive", "ba\tck\rlist\rback\r"),
            ("watch", "\x03"),
            ("interactive", "signal"),
            ("interactive", "exit\r")), 1):
        if number == 1:
            click_control(window, log, "console", wait)
            click_control(window, log, backend, wait)
        click_control(window, log, task, wait)
        previous = window.handle()
        click_control(window, log, "run")
        marker = f"Hub run {2 * number} begin Console"

        def output(text):
            return text.partition(marker)[2]

        wait(lambda text: f"--backend {backend} --console {task}" in output(text), marker)
        require(not is_window(previous), "Hub window survived into the console task")
        if command:
            wait(lambda text: (output(text).count(" adapters: ") >= 2 if task == "watch"
                               else "Commands:" in output(text)), "console task ready")
            require(not mode(handle) & 1, "Physical Ctrl+C still generates a debugger event")
            private_console(os.getpid(), child.pid)
            if command == "signal":
                # The child already inherited its console. Ignore the signal only in this helper.
                check(kernel.SetConsoleCtrlHandler(None, True), "ignore helper Ctrl+C")
                check(kernel.GenerateConsoleCtrlEvent(0, 0), "GenerateConsoleCtrlEvent")
            else:
                type_keys(handle, command)
        window = hub(2 * number + 1)
        require(window.thread_id() == owner, "Changed dispatch thread")
        result = output(log.read_text(errors="replace"))
        require(f"\nHub run {2 * number} end Console exit=0 threadQuit=0 cleanupFailed=0" in result,
                "Unexpected console result")
        require(("cancelled=1" in result) == (command in ("\x03", "signal")), "Bad cancellation")
        if number == 2:
            require("Invalid command" in result, "Unsupported input was silently discarded")
        if number <= 3:
            require(" adapters: " in result, "Missing adapter enumeration")
    # Reenter interactive mode and post WM_QUIT while the console waits for input.
    click_control(window, log, "run")
    wait(lambda text: "Commands:" in text.partition("Hub run 12 begin Console")[2],
         "final interactive task")
    check(post_thread(owner, WM_QUIT, 0, 0), "PostThreadMessageW(WM_QUIT)")
    require(child.wait(timeout=15) == 0, "Hub did not exit normally")
    text = log.read_text(errors="replace")
    require("\nHub run 12 end Console exit=0 threadQuit=1 cleanupFailed=0" in text
            and "Hub run 13" not in text and mode(handle) == original, "Ignored thread quit")


def run(args):
    private_console(os.getpid())
    # A launcher can ignore Ctrl+C even in a new console. Hub inherits this flag at creation.
    check(kernel.SetConsoleCtrlHandler(None, False), "enable Ctrl+C for the Hub child")
    source = args.hub.parent
    log = args.output / "console.log"
    with tempfile.TemporaryDirectory(dir=args.output) as directory:
        exe = shutil.copy2(args.hub, directory)
        for name in ("shaders", "D3D12"):
            if (source / name).exists():
                shutil.copytree(source / name, Path(directory) / name)
        with open("CONIN$", "r+b", buffering=0) as terminal, log.open("wb") as stream:
            handle = w.HANDLE(msvcrt.get_osfhandle(terminal.fileno()))
            original = mode(handle)
            with subprocess.Popen([exe, "--backend", args.backend, "--window-diagnostics"],
                                  stdin=terminal, stdout=stream, stderr=subprocess.STDOUT) as child:
                try:
                    drive(child, handle, original, log, args.backend)
                finally:
                    if child.poll() is None:
                        child.kill()
    print(f"Passed console handoffs ({args.backend}), PID {child.pid}, {log}")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--hub", type=Path, required=True)
    parser.add_argument("--backend", choices=("vulkan", "d3d12"), required=True)
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--isolated", action="store_true", help=argparse.SUPPRESS)
    options = parser.parse_args()
    if options.isolated:
        run(options)
    else:
        options.output.mkdir(parents=True, exist_ok=True)
        startup = subprocess.STARTUPINFO()
        startup.dwFlags |= subprocess.STARTF_USESHOWWINDOW
        result = subprocess.run([sys.executable, "-B", __file__, *sys.argv[1:], "--isolated"],
                                startupinfo=startup, creationflags=subprocess.CREATE_NEW_CONSOLE,
                                stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
        sys.stdout.buffer.write(result.stdout)
        sys.exit(result.returncode)
