"""Check the standalone Viewer's final stdout flush without needing a GPU."""

from pathlib import Path
import subprocess
import sys
import tempfile


def check(viewer, root):
    def run(argument, output):
        return subprocess.run([viewer, argument], cwd=root, stdout=output, stderr=subprocess.PIPE,
                              timeout=10)

    # Help takes the same successful CLI return path as the last window event.
    path = root / "output.txt"
    with path.open("wb") as output:
        result = run("--help", output)
    help_text = path.read_bytes()
    if result.returncode != 0 or not help_text.startswith(b"Usage: origo-viewer"):
        raise AssertionError((result.returncode, result.stderr, help_text[:80]))

    # Redirection succeeds, but the child cannot write buffered bytes to this handle.
    with path.open("rb") as output:
        result = run("--help", output)
        if result.returncode != 1 or b"standard output" not in result.stderr:
            raise AssertionError(("unreported output failure", result.returncode, result.stderr))

        result = run("--invalid-option", output)
        if (result.returncode != 1 or b"unknown option" not in result.stderr or
                b"standard output" in result.stderr):
            raise AssertionError(("lost argument error", result.returncode, result.stderr))
    if path.read_bytes() != help_text:
        raise AssertionError("Unexpected change to the read-only output")


if __name__ == "__main__":
    with tempfile.TemporaryDirectory() as directory:
        check(Path(sys.argv[1]).resolve(), Path(directory))
