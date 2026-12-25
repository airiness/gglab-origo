"""Serve explicitly enabled Origo capture tools over local MCP stdio."""

import argparse
import json
from pathlib import Path
import sys

from mcp_tools import CaptureTools


class RequestLines:
    # Leave room for initialization metadata and JSON escaping of all five report
    # fields. Close the input on overflow so a suffix can never become a request.
    MAX_BYTES = 64 * 1024

    def readline(self):
        line = sys.stdin.buffer.readline(self.MAX_BYTES + 1)
        if len(line) > self.MAX_BYTES:
            print("MCP request exceeds 64 KiB. Closing input.", file=sys.stderr)
            return ""
        return line.decode("utf-8")


async def serve(access):
    import anyio
    from mcp import stdio_server
    from mcp.server import Server
    from mcp_types import CallToolResult, ListToolsResult, TextContent, Tool, ToolAnnotations

    tools = []
    for name, (description, limits) in access.tools.items():
        schema = dict(type="object", required=list(limits), additionalProperties=False,
                      properties={key: dict(type="string", minLength=1, maxLength=size)
                                  for key, size in limits.items()})
        tools.append(Tool(name=name, description=description, inputSchema=schema,
                          annotations=ToolAnnotations(readOnlyHint=name != "write_report",
                                                      destructiveHint=False, openWorldHint=False)))

    async def list_tools(context, params):
        return ListToolsResult(tools=tools)

    # Keep the transport responsive while one bounded pipe or file operation is in progress.
    # Refuse concurrent requests instead of queuing writes beyond their caller's lifetime.
    lock = anyio.Lock()

    async def call_tool(context, params):
        try:
            lock.acquire_nowait()
        except anyio.WouldBlock:
            result = dict(status="busy")
        else:
            try:
                args = params.arguments if params.arguments is not None else {}
                result = await anyio.to_thread.run_sync(access.call, params.name, args)
            finally:
                lock.release()
        result["schema"] = "origo.capture-mcp/1"
        text = json.dumps(result, separators=(",", ":"), allow_nan=False)
        return CallToolResult(content=[TextContent(type="text", text=text)], structuredContent=result,
                              isError=result["status"] != "ok")

    server = Server("origo-capture", version="1", on_list_tools=list_tools, on_call_tool=call_tool)
    async with stdio_server(stdin=anyio.wrap_file(RequestLines())) as (incoming, outgoing):
        await server.run(incoming, outgoing, server.create_initialization_options())


def main():
    parser = argparse.ArgumentParser(description=__doc__, allow_abbrev=False)
    parser.add_argument("--live", action="store_true", help="enable read-only local Viewer queries on Windows")
    parser.add_argument("--snapshot", type=Path, help="one execution snapshot package")
    parser.add_argument("--selection", type=Path, help="saved selection or JSON shared reply")
    parser.add_argument("--reports", type=Path, help="allow new reports under this existing directory")
    args = parser.parse_args()
    if args.live and sys.platform != "win32":
        parser.error("--live requires Windows")
    try:
        access = CaptureTools(online=args.live, snapshot=args.snapshot, selection=args.selection,
                              reports=args.reports)
    except (OSError, ValueError) as error:
        parser.error(str(error))
    try:
        import anyio
        anyio.run(serve, access)
    except ModuleNotFoundError as error:
        parser.error(f"{error}. Install mcp==2.4.1 in the adapter environment.")


if __name__ == "__main__":
    main()
