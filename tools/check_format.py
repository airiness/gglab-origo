"""Check the working tree with Origo's pinned C++ formatter."""

import codecs
import os
import re
import shutil
import subprocess
import sys
from pathlib import Path


ROOT = Path(__file__).resolve().parents[1]
MAJOR_VERSION = 22


def formatter_candidates():
    override = os.environ.get("ORIGO_CLANG_FORMAT")
    if override:
        yield override
        return

    for name in ("clang-format", f"clang-format-{MAJOR_VERSION}"):
        executable = shutil.which(name)
        if executable:
            yield executable

    program_files = os.environ.get("ProgramFiles(x86)")
    if program_files:
        vswhere = Path(program_files) / "Microsoft Visual Studio/Installer/vswhere.exe"
        if vswhere.is_file():
            pattern = r"VC\Tools\Llvm\x64\bin\clang-format.exe"
            result = subprocess.check_output(
                [vswhere, "-utf8", "-products", "*", "-find", pattern], encoding="utf-8-sig"
            )
            yield from result.splitlines()


def find_formatter():
    observed = []
    for executable in formatter_candidates():
        output = subprocess.check_output([executable, "--version"], text=True).strip()
        match = re.search(r"\bclang-format version ((\d+)\.\d+\.\d+)", output)
        if match and int(match.group(2)) == MAJOR_VERSION:
            return executable, match.group(1)
        observed.append(f"{executable}: {output}")
    raise RuntimeError(
        f"clang-format {MAJOR_VERSION}.x is required. Set ORIGO_CLANG_FORMAT to its executable."
        + "".join(f"\n  Found {item}" for item in observed)
    )


def cpp_files():
    # An attribute pathspec on ls-files can prune whole untracked directories.
    tracked_and_new = subprocess.check_output(
        ["git", "ls-files", "--cached", "--others", "--exclude-standard", "--deduplicate", "-z"],
        cwd=ROOT,
    )
    attributes = subprocess.check_output(
        ["git", "check-attr", "-z", "--stdin", "origo-format"], cwd=ROOT, input=tracked_and_new
    ).split(b"\0")
    # Each record contains a path, attribute name and value, all NUL-terminated.
    for offset in range(0, len(attributes) - 1, 3):
        name, _, value = attributes[offset:offset + 3]
        if value != b"set":
            continue
        path = ROOT / os.fsdecode(name)
        if not path.is_symlink() and path.is_file():
            yield path


def source_text_error(path):
    data = path.read_bytes()
    if data.startswith(codecs.BOM_UTF8):
        return "UTF-8 BOM is not allowed"
    try:
        data.decode("utf-8")
    except UnicodeDecodeError as error:
        return f"invalid UTF-8 at byte offset {error.start}"
    if data and not data.endswith(b"\n"):
        return "missing final newline"
    return None


def main():
    formatter, version = find_formatter()
    style = f"--style=file:{ROOT / '.clang-format'}"
    # Validate the configuration even before the first C++ file is added.
    subprocess.run(
        [formatter, style, "--dump-config"], cwd=ROOT, stdout=subprocess.DEVNULL, check=True
    )
    checked = 0
    failed = 0
    for path in cpp_files():
        checked += 1
        error = source_text_error(path)
        if error:
            print(f"{path.relative_to(ROOT)}: {error}", file=sys.stderr)
            failed += 1
            continue
        result = subprocess.run([formatter, style, "--dry-run", "--Werror", path], cwd=ROOT)
        if result.returncode:
            failed += 1
    print(f"clang-format {version}: checked {checked} C++ file(s), {failed} failed.")
    return 1 if failed else 0


if __name__ == "__main__":
    try:
        sys.exit(main())
    except (OSError, RuntimeError, subprocess.CalledProcessError) as error:
        print(f"Format check failed: {error}", file=sys.stderr)
        sys.exit(1)
