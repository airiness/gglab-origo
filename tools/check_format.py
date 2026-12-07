"""Check C++ and Slang sources with Origo's pinned formatters."""

import codecs
import json
import os
import queue
import re
import shutil
import subprocess
import sys
import threading
import time
from pathlib import Path


ROOT = Path(__file__).resolve().parents[1]
MAJOR_VERSION = 22
SLANG_EXTENSIONS = {".slang", ".slangh"}
LSP_TIMEOUT = 30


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


def find_slangd():
    cmake = (ROOT / "cmake/Slang.cmake").read_text(encoding="utf-8")
    match = re.search(r'^set\(ORIGO_SLANG_VERSION "([^"]+)"\)$', cmake, re.MULTILINE)
    if not match:
        raise RuntimeError("Could not read the pinned Slang version from cmake/Slang.cmake.")
    version = match.group(1)
    suffix = ".exe" if os.name == "nt" else ""
    override = os.environ.get("ORIGO_SLANGD")
    if override:
        candidates = [Path(override)]
    else:
        on_path = shutil.which("slangd")
        candidates = [Path(on_path)] if on_path else []
        candidates.extend(sorted(ROOT.glob(f"build/*/_deps/origo_slang-src/bin/slangd{suffix}")))

    observed = []
    for candidate in candidates:
        executable = candidate.resolve()
        compiler = executable.with_name(f"slangc{suffix}")
        if not executable.is_file() or not compiler.is_file():
            observed.append(f"{executable}: slangd and its companion slangc must both exist")
            continue
        output = subprocess.check_output(
            [compiler, "-version"], stderr=subprocess.STDOUT, encoding="utf-8", timeout=10
        ).strip()
        if output == version:
            return executable, version
        observed.append(f"{executable}: Slang {output}")
    raise RuntimeError(
        f"Slang {version} is required. Set ORIGO_SLANGD to slangd from its release package."
        + "".join(f"\n  Found {item}" for item in observed)
    )


class SlangFormatter:
    def __init__(self, process, clang_format, style_file):
        self.process = process
        self.inbox = queue.Queue()
        self.request_id = 0
        self.configured = False
        self.settings = {
            "slang.format.clangFormatLocation": str(clang_format),
            "slang.format.clangFormatStyle": f"file:{style_file.as_posix()}",
            "slang.format.clangFormatFallbackStyle": "none",
            "slang.searchInAllWorkspaceDirectories": False,
        }
        threading.Thread(target=self.read_messages, daemon=True).start()

    def read_messages(self):
        # The reader keeps draining notifications while the main thread waits for a response.
        stream = self.process.stdout
        try:
            while True:
                headers = {}
                line = stream.readline()
                while line.strip():
                    name, value = line.decode("ascii").split(":", 1)
                    headers[name.lower()] = value.strip()
                    line = stream.readline()
                if not line:
                    raise EOFError("slangd closed its output stream")
                size = int(headers["content-length"])
                self.inbox.put(json.loads(stream.read(size)))
        except (EOFError, KeyError, OSError, ValueError) as error:
            self.inbox.put(error)

    def send(self, **message):
        body = json.dumps(dict(jsonrpc="2.0", **message)).encode("utf-8")
        packet = f"Content-Length: {len(body)}\r\n\r\n".encode("ascii") + body
        self.process.stdin.write(packet)
        self.process.stdin.flush()

    def receive(self, operation, deadline):
        remaining = deadline - time.monotonic()
        if remaining <= 0:
            raise RuntimeError(f"slangd timed out on {operation}.")
        try:
            message = self.inbox.get(timeout=remaining)
        except queue.Empty:
            raise RuntimeError(f"slangd timed out on {operation}.") from None
        if isinstance(message, Exception):
            raise RuntimeError(f"slangd failed during {operation}: {message}") from message
        if message.get("method") == "workspace/configuration":
            items = message["params"]["items"]
            self.send(id=message["id"], result=[self.settings.get(item["section"]) for item in items])
            self.configured = True
        elif "method" in message and "id" in message:
            self.send(id=message["id"], error={"code": -32601, "message": "Method not supported"})
        return message

    def request(self, method, params=None):
        self.request_id += 1
        self.send(id=self.request_id, method=method, params=params)
        deadline = time.monotonic() + LSP_TIMEOUT
        while True:
            message = self.receive(method, deadline)
            if "method" not in message and message.get("id") == self.request_id:
                if "error" in message:
                    raise RuntimeError(f"slangd rejected {method}: {message['error']}")
                return message["result"]

    def start(self):
        result = self.request("initialize", {
            "rootUri": ROOT.as_uri(),
            "capabilities": {"workspace": {"configuration": True}},
        })
        if not result["capabilities"].get("documentFormattingProvider"):
            raise RuntimeError("slangd does not support document formatting.")
        self.send(method="initialized", params={})
        deadline = time.monotonic() + LSP_TIMEOUT
        while not self.configured:
            self.receive("workspace configuration", deadline)
        # slangd can return no edits when it cannot run clang-format. Exercise the connection
        # with an in-memory document before accepting empty results from real sources.
        probe = "float square(float value){return value*value;}\n"
        if not self.edits(ROOT / ".origo-format-probe.slang", probe):
            raise RuntimeError("slangd could not format the probe. Check the formatter paths and style.")

    def edits(self, path, source):
        document = {"uri": path.as_uri()}
        self.send(method="textDocument/didOpen", params={
            "textDocument": dict(document, languageId="slang", version=1, text=source),
        })
        result = self.request("textDocument/formatting", {
            "textDocument": document,
            "options": {"tabSize": 4, "insertSpaces": True},
        })
        self.send(method="textDocument/didClose", params={"textDocument": document})
        return result or []

    def stop(self):
        self.request("shutdown")
        self.send(method="exit")
        self.process.wait(timeout=5)


def source_files():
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


def source_text_error(data):
    if data.startswith(codecs.BOM_UTF8):
        return "UTF-8 BOM is not allowed"
    try:
        data.decode("utf-8")
    except UnicodeDecodeError as error:
        return f"invalid UTF-8 at byte offset {error.start}"
    if data and not data.endswith(b"\n"):
        return "missing final newline"
    return None


def check_slang_files(paths, clang_format, style_file):
    executable, version = find_slangd()
    clang_format = Path(clang_format).resolve()
    env = dict(os.environ)
    env["PATH"] = str(clang_format.parent) + os.pathsep + env.get("PATH", "")
    failed = 0
    with subprocess.Popen(
        [executable], cwd=ROOT, env=env, stdin=subprocess.PIPE, stdout=subprocess.PIPE
    ) as process:
        try:
            formatter = SlangFormatter(process, clang_format, style_file)
            formatter.start()
            for path in paths:
                data = path.read_bytes()
                error = source_text_error(data)
                if not error:
                    edits = formatter.edits(path, data.decode("utf-8"))
                    if edits:
                        line = min(edit["range"]["start"]["line"] for edit in edits) + 1
                        error = f"{line}: Slang formatting differs"
                if error:
                    print(f"{path.relative_to(ROOT)}: {error}", file=sys.stderr)
                    failed += 1
            formatter.stop()
        finally:
            if process.poll() is None:
                process.kill()
    print(f"slangd {version}: checked {len(paths)} Slang file(s), {failed} failed.")
    return failed


def main():
    formatter, version = find_formatter()
    style_file = ROOT / ".clang-format"
    style = f"--style=file:{style_file}"
    # Validate the configuration even before the first C++ file is added.
    subprocess.run(
        [formatter, style, "--dump-config"], cwd=ROOT, stdout=subprocess.DEVNULL, check=True
    )
    checked = 0
    failed = 0
    shader_paths = []
    for path in source_files():
        if path.suffix in SLANG_EXTENSIONS:
            shader_paths.append(path)
            continue
        checked += 1
        error = source_text_error(path.read_bytes())
        if error:
            print(f"{path.relative_to(ROOT)}: {error}", file=sys.stderr)
            failed += 1
            continue
        result = subprocess.run([formatter, style, "--dry-run", "--Werror", path], cwd=ROOT)
        if result.returncode:
            failed += 1
    print(f"clang-format {version}: checked {checked} C++ file(s), {failed} failed.")
    if shader_paths:
        failed += check_slang_files(shader_paths, formatter, style_file)
    return 1 if failed else 0


if __name__ == "__main__":
    try:
        sys.exit(main())
    except (OSError, RuntimeError, subprocess.SubprocessError) as error:
        print(f"Format check failed: {error}", file=sys.stderr)
        sys.exit(1)
