"""Exercise the packaged capture tools directly or over the official MCP stdio transport."""

import argparse
import asyncio
from contextlib import asynccontextmanager
import hashlib
import json
from pathlib import Path
import subprocess
import sys
import tempfile


def require(condition, message):
    if not condition:
        raise ValueError(message)


@asynccontextmanager
async def connect(args, options, names):
    if args.stdio:
        import mcp
        params = mcp.StdioServerParameters(command=sys.executable, args=["-B", "-I", str(args.adapter), *options])
        async with mcp.Client(params, read_timeout_seconds=10) as client:
            tools = (await client.list_tools()).tools
            require({t.name for t in tools} == names and len(tools) == len(names), tools)
            for tool in tools:
                schema = tool.input_schema
                require(schema["additionalProperties"] is False and
                        set(schema["properties"]) == set(schema["required"]), schema)
                require(tool.annotations.read_only_hint == (tool.name != "write_report"), tool)
            print("Negotiated", client.protocol_version, sorted(names))

            async def call(name, status="ok", **kwargs):
                result = await client.call_tool(name, kwargs)
                value = result.structured_content
                require(value["schema"] == "origo.capture-mcp/1" and result.is_error == (status != "ok")
                        and json.loads(result.content[0].text) == value
                        and value["status"] == status, (name, status, result))
                return value

            yield call
    else:
        # Core tests import the packaged operations in an interpreter without site packages.
        from mcp_tools import CaptureTools
        paths = {key[2:]: Path(value) for key, value in zip(options[::2], options[1::2])}
        access = CaptureTools(**paths)
        require(set(access.tools) == names, access.tools)

        async def call(name, status="ok", **kwargs):
            value = access.call(name, kwargs)
            require(value["status"] == status, (name, status, value))
            return value

        yield call


async def offline(args, root):
    source = root / "source"
    source.mkdir()
    subprocess.run([args.producer, source], check=True, timeout=15)
    package = source / "slice"
    data = json.loads((package / "execution.json").read_bytes())
    entry = package / "manifest.json"
    original = entry.read_bytes()
    selection = root / "selection.json"
    ref = dict(schema="origo.selection/1", revision="1", primary=data["primary"]["id"],
               output=data["output"]["id"], publication=data["publication"], focus="output", section=None)
    selection.write_bytes(json.dumps(ref).encode())
    options = ["--snapshot", str(package), "--selection", str(selection)]
    if args.stdio:
        # An overlong frame must not be split into a request and a trailing command.
        proc = subprocess.run([sys.executable, "-I", "-B", args.adapter, *options],
                              input=b" " * (64 * 1024) + b'{}\n{}\n', capture_output=True, timeout=10)
        require(proc.returncode == 0 and not proc.stdout and b"exceeds 64 KiB" in proc.stderr,
                (proc.returncode, proc.stderr))
    fields = dict(author="Reviewer", ruleVersion="output/1", finding="Submitted output.",
                  limits="Presentation failed.", nextExperiment="Check a later submission.")
    async with connect(args, options, {"open_snapshot"}) as call:
        await call("list_sessions", "denied")
        await call("write_report", "denied", **fields)
        await call("open_snapshot", "invalid", path="../source")
        first = await call("open_snapshot")
        require(first["selection"] == ref and first["execution"] == data, "lost selection or evidence")
    parent = root / "reports"
    parent.mkdir()
    async with connect(args, [*options, "--reports", str(parent)], {"open_snapshot", "write_report"}) as call:
        await call("write_report", "stale", handle=first["handle"], **fields)
        opened = await call("open_snapshot")
        handle = opened["handle"]
        require(opened["source"]["manifestSha256"] == hashlib.sha256(original).hexdigest() and
                opened["execution"]["output"]["id"]["point"] == str(2**64 - 1), "lossy source identity")
        await call("write_report", "stale", handle=first["handle"], **fields)
        await call("write_report", "invalid", handle=handle, path="elsewhere", **fields)
        for text in (True, " ", "x\ny", "x" * 1025, "界" * 342):
            await call("write_report", "invalid", handle=handle, **dict(fields, author=text))
        selection.write_bytes(json.dumps(dict(ref, revision="2")).encode())
        await call("write_report", "stale", handle=handle, **fields)
        selection.write_bytes(json.dumps(ref).encode())
        entry.write_bytes(original + b" ")
        await call("write_report", "stale", handle=handle, **fields)
        changed = await call("open_snapshot")
        require(changed["handle"] != handle, "reused handle across manifests")
        entry.write_bytes(b"{}")
        await call("open_snapshot", "verification-failed")
        await call("write_report", "verification-failed", handle=changed["handle"], **fields)
        entry.write_bytes(original)
        require(not list(parent.iterdir()), "rejected call created a report")
        handle = (await call("open_snapshot"))["handle"]
        published = await call("write_report", handle=handle, **fields)
        await call("write_report", "conflict", handle=handle, **fields)
        require(published["investigation"]["source"] == first["source"], "source changed")
        parent.rename(root / "previous")
        parent.mkdir()
        await call("write_report", "denied", handle=handle, **fields)
        require(not list(parent.iterdir()), "wrote into a substituted directory")
    moved = root / "moved"
    (root / "previous" / published["reportDirectory"]).rename(moved)
    result = subprocess.run([sys.executable, "-B", "-I", "-S", args.reader, moved,
                             "--open-report", "--selection", selection], capture_output=True, timeout=10)
    require(result.returncode == 0, result.stderr)
    report = json.loads(result.stdout)
    require(report["investigation"] == published["investigation"] and report["execution"] == data,
            "reader could not reproduce returned evidence")
    print("Verified offline identity, revisions, restricted paths, corruption, relocation and write conflicts")


async def online(args):
    child = subprocess.Popen([args.host, "--serve"], stdin=subprocess.PIPE, stdout=subprocess.PIPE, text=True)

    def action(command):
        print(command, file=child.stdin, flush=True)
        line = child.stdout.readline().strip()
        require(line, command)
        return line

    try:
        endpoint = child.stdout.readline().strip()
        async with connect(args, ["--live"], {"list_sessions", "shared_selection", "show_submission"}) as call:
            sessions = (await call("list_sessions"))["sessions"]
            require([s["endpoint"] for s in sessions].count(endpoint) == 1, "missing host")
            query = dict(endpoint=endpoint, operation="1", submission="3")
            row = (await call("show_submission", **query))["evidence"]
            require(row["run"] == str(2**60 + 1) and row["primary"]["submission"] == "3", row)
            await call("shared_selection", "not-found", endpoint=endpoint)
            for value in ("01", "0", 1, "1 3", str(2**64), "9" * 4096):
                await call("show_submission", "invalid", **dict(query, operation=value))
            await call("show_submission", "invalid", **dict(query, endpoint=endpoint + " ../file"))
            await call("show_submission", "mismatch", **dict(query, submission="4"))
            for name in ("freeze", "export", "observe", "cancel", "open_report", "write_report"):
                await call(name, "denied")
            action("lock")
            await call("show_submission", "restricted", **query)
            await call("shared_selection", "restricted", endpoint=endpoint)
            action("unlock")
            action("rotate")
            await call("show_submission", "expired", **query)
            newer = action("restart")
            await call("show_submission", "unavailable", **query)
            await call("show_submission", **dict(query, endpoint=newer))
            current = action("reenter")
            await call("show_submission", "unavailable", **dict(query, endpoint=newer))
            action("revoke")
            await call("shared_selection", "unavailable", endpoint=current)
        print("exit", file=child.stdin, flush=True)
        require(child.wait(timeout=5) == 0, "host shutdown")
        print("Verified explicit endpoint, exact IDs, restrictions, eviction, restart and revocation")
    finally:
        if child.poll() is None:
            child.kill()
            child.wait()


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("adapter", type=Path)
    parser.add_argument("reader", type=Path)
    parser.add_argument("producer", type=Path)
    parser.add_argument("--stdio", action="store_true", help="use the SDK in this interpreter")
    parser.add_argument("--host", type=Path, help="Windows live test host for --stdio")
    options = parser.parse_args()
    options.adapter = options.adapter.resolve()
    if not options.stdio:
        sys.path.insert(0, str(options.adapter))
    with tempfile.TemporaryDirectory() as directory:
        asyncio.run(offline(options, Path(directory)))
    if options.host:
        require(options.stdio, "--host requires --stdio")
        asyncio.run(online(options))
