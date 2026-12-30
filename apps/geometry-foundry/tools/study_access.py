"""One launcher-pinned Foundry grant for CLI and the existing Capture MCP adapter."""

import argparse
import json
from pathlib import Path
import re
import runpy
import sys


ENDPOINT = re.compile(
    r"origo\.foundry\.v1\.(?P<pid>[1-9][0-9]{0,9})\.(?P<backend>vulkan|d3d12)\."
    r"(?P<session>[0-9a-f]{32})\.(?P<run>[1-9][0-9]{0,19})\.(?P<generation>1)"
)


def registration(endpoint):
    match = ENDPOINT.fullmatch(endpoint)
    if not match or int(match["pid"]) >= 2**32 or int(match["run"]) >= 2**64:
        raise ValueError("Invalid Foundry endpoint")
    return match


def validate(live, endpoint, reply):
    expected = registration(endpoint)
    if (not isinstance(reply, dict) or reply.get("schema") != live.SCHEMA
            or reply.get("application") != "foundry" or reply.get("endpoint") != endpoint
            or reply.get("run") != expected["run"] or reply.get("backend") != expected["backend"]
            or reply.get("deviceGeneration") != expected["generation"]
            or type(reply.get("restricted")) is not bool):
        raise ValueError("Wrong application, session, Run or device")
    if reply["restricted"]:
        return dict(status="restricted")
    if reply.get("status") != "ok":
        return dict(status="denied")
    live.check_shared(reply)
    if reply["coverage"] != "live":
        return dict(status="expired")
    if not re.fullmatch("[a-f0-9]{64}", reply["manifestSha256"]):
        raise ValueError("Missing frozen identity")
    return reply


def shared(live, endpoint):
    # Use the same peer and overlapped transfer checks. Viewer registrations
    # remain Viewer-only. There is no discovery or latest-session fallback.
    expected = registration(endpoint)
    win = live.win
    path = live.ROOT + endpoint
    win.WaitNamedPipe(path, live.TIMEOUT_MS)
    flags = win.FILE_FLAG_OVERLAPPED | live.SECURITY_SQOS_PRESENT | live.SECURITY_IDENTIFICATION
    handle = win.CreateFile(path, win.GENERIC_READ | live.FILE_WRITE_DATA, 0, 0,
                            win.OPEN_EXISTING, flags, 0)
    try:
        live.check_server(handle, expected)
        message = (endpoint + " shared").encode("ascii")
        _, count = live.complete(win.WriteFile(handle, message, overlapped=True))
        if count != len(message):
            raise OSError("Incomplete request")
        response, _ = live.complete(win.ReadFile(handle, live.MAX_RESPONSE, overlapped=True))
        return validate(live, endpoint, json.loads(response.getbuffer()))
    finally:
        win.CloseHandle(handle)


class Investigation:
    """No client paths, history browsing, export jobs or selection changes."""

    def __init__(self, endpoint, root, reports=None, first=False):
        import live
        from mcp_tools import CaptureTools
        registration(endpoint)
        self.live, self.endpoint = live, endpoint
        self.first = first
        self.access = CaptureTools(snapshot=root / ("view-1" if first else "view-2"),
                                   selection=root / ("first.json" if first else "bookmark.json"),
                                   reports=reports)
        self.tools = dict(self.access.tools)
        self.tools["shared_selection"] = ("Read only the explicitly shared Foundry bookmark.", {})

    def call(self, name, arguments):
        if name not in self.tools:
            return dict(status="denied")
        if not isinstance(arguments, dict) or arguments.keys() != self.tools[name][1].keys():
            return dict(status="invalid")
        try:
            grant = shared(self.live, self.endpoint)
            if grant["status"] != "ok":
                return grant
            ref = grant["selection"]
            if (ref["revision"], ref["publication"]["sequence"]) != (
                    ("2", "1") if self.first else ("1", "2")):
                return dict(status="mismatch")
            if name == "shared_selection":
                return grant
            # Never return a path-selected snapshot under an unrelated live grant.
            snapshot = self.access.read()
            if (json.dumps(snapshot.selection, sort_keys=True) != json.dumps(grant["selection"], sort_keys=True)
                    or snapshot.source["manifestSha256"] != grant["manifestSha256"]
                    or snapshot.source["cutoff"] != grant["cutoff"]):
                return dict(status="mismatch")
            if self.first and snapshot.result["execution"]["work"]["state"] != "available":
                return dict(status="unavailable")
            if shared(self.live, self.endpoint) != grant:
                return dict(status="stale")
            if name == "open_snapshot":
                result = self.access.call(name, arguments)
                if result.get("source") != snapshot.source or result.get("selection") != snapshot.selection:
                    return dict(status="stale")
                return result
            # The Capture adapter independently checks the original handle,
            # manifest, selection and launcher-authorized report directory.
            return self.access.call(name, arguments)
        except PermissionError:
            return dict(status="denied")
        except OSError:
            return dict(status="unavailable")
        except (TypeError, ValueError, LookupError, AttributeError, RecursionError):
            return dict(status="verification-failed")


def stdio(access, lines):
    """Small synchronous MCP stdio profile for disconnected SDK-free workstations."""
    initialized = ready = False
    versions = ("2025-11-25", "2025-06-18", "2025-03-26", "2024-11-05")
    for line in iter(lines.readline, ""):
        response = dict(jsonrpc="2.0", id=None)
        try:
            message = json.loads(line)
            if type(message) is not dict or message.get("jsonrpc") != "2.0":
                raise ValueError("Invalid request")
            method = message["method"]
            if "id" not in message:
                if initialized and method == "notifications/initialized":
                    ready = True
                continue
            if type(message["id"]) not in (str, int):
                raise ValueError("Invalid id")
            response["id"] = message["id"]
            params = message.get("params", {})
            if method == "initialize" and not initialized:
                version = params["protocolVersion"]
                initialized = True
                response["result"] = dict(protocolVersion=version if version in versions else versions[0],
                                          capabilities=dict(tools={}),
                                          serverInfo=dict(name="origo-foundry", version="1"))
            elif method == "ping":
                response["result"] = {}
            elif ready and method == "tools/list":
                tools = []
                for name, (description, limits) in access.tools.items():
                    properties = {k: dict(type="string", minLength=1, maxLength=v) for k, v in limits.items()}
                    schema = dict(type="object", properties=properties, required=list(limits),
                                  additionalProperties=False)
                    tools.append(dict(name=name, description=description, inputSchema=schema,
                                      annotations=dict(readOnlyHint=name != "write_report",
                                                       destructiveHint=False, openWorldHint=False)))
                response["result"] = dict(tools=tools)
            elif ready and method == "tools/call":
                result = access.call(params["name"], params.get("arguments", {}))
                result["schema"] = "origo.capture-mcp/1"
                response["result"] = dict(structuredContent=result, isError=result["status"] != "ok",
                                          content=[dict(type="text", text=json.dumps(result))])
            else:
                response["error"] = dict(code=-32601, message="Method unavailable")
        except (ValueError, LookupError, TypeError, AttributeError, RecursionError):
            response["error"] = dict(code=-32600, message="Invalid request")
        print(json.dumps(response, allow_nan=False), flush=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("adapter", type=Path, help="Trusted local capture-mcp.pyz")
    parser.add_argument("endpoint")
    parser.add_argument("root", type=Path)
    parser.add_argument("--reports", type=Path, help="Explicit return directory for MCP reports")
    parser.add_argument("--first", action="store_true",
                        help="Require a separately shared first view instead of the crossing")
    parser.add_argument("--mode", choices=("shared_selection", "open_snapshot", "mcp"),
                        default="open_snapshot")
    args = parser.parse_args()
    sys.path.insert(0, str(args.adapter.resolve(strict=True)))
    access = Investigation(args.endpoint, args.root, args.reports, args.first)
    if args.mode == "mcp":
        adapter = runpy.run_path(str(args.adapter.resolve()))
        try:
            import anyio
            import mcp
        except ModuleNotFoundError:
            stdio(access, adapter["RequestLines"]())
        else:
            anyio.run(adapter["serve"], access)
        return 0
    result = access.call(args.mode, {})
    print(json.dumps(result, allow_nan=False))
    return 0 if result["status"] == "ok" else 3


if __name__ == "__main__":
    sys.exit(main())
