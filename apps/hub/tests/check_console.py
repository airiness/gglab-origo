"""Check the standalone console entry with redirected input and no GPU or desktop."""

from pathlib import Path
import shutil
import subprocess
import sys
import tempfile


def check(options, data, code, expected):
    run = subprocess.run([exe, "--console", *options], input=data, stdout=subprocess.PIPE,
                         stderr=subprocess.STDOUT, timeout=5)
    if run.returncode != code or expected not in run.stdout or b"Hub run " in run.stdout:
        raise RuntimeError(f"{options}, exit={run.returncode}, output={run.stdout!r}")


if __name__ == "__main__":
    with tempfile.TemporaryDirectory() as directory:
        # Keep the executable away from shaders, settings and any user workspace.
        exe = shutil.copy2(sys.argv[1], directory)
        check(["interactive"], b"help\r\nback\r\n\x03", 0, b"Commands:")
        check(["interactive"], b"exit\n\x03", 0, b"Commands:")
        check(["interactive"], b"partial", 0, b"Commands:")
        check(["interactive"], b"partial\x03", 130, b"Console task cancelled")
        check(["interactive", "--window-diagnostics"], b"", 1, b"requires a window")
        check(["interactive", "--console", "watch"], b"", 1, b"expected one --console")
        check(["shell"], b"", 1, b"expected --console")
        if (Path(directory) / "origo-hub.json").exists():
            raise RuntimeError("Standalone tasks wrote Hub preferences")
