# External MCP adapter

Use the Capture adapter to read a shared Windows Viewer submission, open a frozen
snapshot offline or [return a report](investigation.md#return-an-investigation-report).
The launcher chooses the capabilities and paths for one stdio connection.

## Build the adapter

Build `origo-capture-mcp` with Capture IO enabled. Its output is
`capture-mcp.pyz` in the build root. Only the stdio process needs the
[Python MCP SDK](https://github.com/modelcontextprotocol/python-sdk).
The Viewer, CLI and standalone reader keep their existing dependencies.

Use the [offline build](README.md#build-the-offline-tools) and a dedicated environment
with Python 3.11 or newer. Run from the repository root in PowerShell.

```powershell
$io = "build/archive"
cmake --build $io --config Release --target origo-capture-mcp origo-capture
python -m venv "$io/mcp-env"
$python = (Resolve-Path "$io/mcp-env/Scripts/python.exe").Path
& $python -I -m pip install "mcp==2.4.1"
$adapter = (Resolve-Path "$io/capture-mcp.pyz").Path
```

## Choose access

Configure the MCP client to launch `$python` with `-I`, `-B`, the absolute adapter
filename and the chosen options as separate arguments. Enable at least one read
capability. Only add `--reports` when the client should write a report.

| Launch options | Tools and inputs |
| --- | --- |
| `--live` on Windows | `list_sessions()` verifies local registrations. Pass an exact `endpoint` to `shared_selection`. Call `show_submission` with that endpoint and the primary `operation` and `submission` as decimal strings. |
| `--snapshot DIR --selection FILE` | `open_snapshot()` verifies the fixed pair and returns the execution, selection, source and a process-local `handle`. This also works offline. |
| Add `--reports PARENT` to that pair | `write_report` takes the handle, `author`, `ruleVersion`, `finding`, `limits` and `nextExperiment`. It rechecks the selection and exact manifest, then [writes the report](investigation.md#return-an-investigation-report) from those verified bytes. |

For offline review, use the [saved Viewer reference](../../../apps/viewer/live-capture.md#share-a-selection-and-return-a-report)
or a successful `--json shared` response. Pair it with the exported snapshot from the same
submission. Neither file requires a running Viewer.

```powershell
$snapshot = Read-Host "Execution snapshot directory"
$selection = Read-Host "Selection file"
$arguments = @("-I", "-B", $adapter,
    "--snapshot", (Resolve-Path $snapshot).Path,
    "--selection", (Resolve-Path $selection).Path)
```

To allow report writing, append `--reports` and an existing parent directory to the
arguments. Use the Viewer working directory for direct navigation. For online lookup,
enable [read access in Viewer](../../../apps/viewer/live-capture.md#read-a-running-viewer)
and pass `--live` to the adapter on Windows. Online lookup works on its own or alongside
the file options. Tool arguments cannot change paths or permissions.

## Session and errors

The adapter uses stdio only. It never requests new GPU work, freezes data,
exports files from the Viewer or changes a selection. Online reads follow the
Viewer measurement and revocation policy. A previously delivered file remains
available offline. Close the process to discard the handle. Start a new
process to grant different paths.

Results carry `origo.capture-mcp/1` and a `status` in structured content and
JSON text. Live summary IDs are decimal strings. A failed call sets
`isError`. Check `expired`, `restricted`, `denied`, `unavailable`, `stale`,
`verification-failed` or `conflict` before retrying. A shared reference can
still resolve with `coverage` set to `expired`. Only one operation runs at a
time. Overlapping requests can return `busy`. An input line over 64 KiB
closes the stream. If a write is interrupted, inspect the destination before
retrying. Existing report directories are never replaced.
