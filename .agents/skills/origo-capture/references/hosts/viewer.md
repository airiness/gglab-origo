# Viewer host

Use this guide for an identified Origo Viewer endpoint, Viewer workload or
Viewer-specific delivery. A generic execution snapshot does not establish which
application produced it. For package-only tasks, [verify offline](../investigation.md)
without contacting a host.

## Read a shared submission

Use only an already authorized Windows session. Do not enable sharing on the user's
behalf. `--capture-live` makes summaries readable to eligible processes in the same
Windows logon. Sharing a selection does not enable that service.

1. Resolve the endpoint from the user's exact target. Use `list_sessions` for
   discovery if needed. Never guess by recency or select an arbitrary process.
2. For a shared selection, call `shared_selection(endpoint)`. Check `status` and
   `coverage`. Pin the Run, selection revision, primary ID, publication, optional
   output, focus and section before continuing.
3. Call `show_submission` with that endpoint and the **primary** `operation` and
   `submission` as decimal strings, even for output focus. For an explicitly
   identified submission use its primary IDs directly. Check Run, graph, point,
   publication and output against the reference. Limit conclusions to the
   fields actually returned.
   Keep the query cutoff separate from any frozen cutoff.

For CLI access use the trusted Windows client `tools/capture/live.py`
from a checkout or deployment. The following are separate PowerShell commands.
Choose the relevant request after checking the preceding response. Set `$operation`
and `$submission` from `selection.primary` without numeric rounding.

```powershell
python -I -B -S "$client" --json list
python -I -B -S "$client" --json status "$endpoint"
python -I -B -S "$client" --json shared "$endpoint"
python -I -B -S "$client" --json show "$endpoint" "$operation" "$submission"
```

- `coverage=expired` can accompany `status=ok` on a shared reference. Keep the
  locator. Look for a matching exported snapshot or report. Never use `latest`
  to replace a missing, revoked or expired selection. Use `--json latest` only
  when the user asks for the most recent submission on that exact endpoint.
- During a pending or active fixed measurement the CLI can query status only.
  Stop on `restricted` or `denied`. A stale or unavailable endpoint requires a
  newly identified target. Avoid polling busy sessions.
- Querying does not acquire a Hold, fetch new GPU data or move the UI. The MCP
  adapter exposes no capture controls. For a requested handoff follow the
  [report guide](../reporting.md). For a separate, explicitly authorized capture
  request consult `apps/viewer/live-capture.md` in a matching checkout.

## Interpret a Viewer result

- Follow the primary scene through its associated output and presentation. A new
  camera view or a subsequent Detailed request describes another submission.
- For `viewer-detailed/1` inspect the producer verdict and any `contentError`.
  A truncated compact list can omit a visible section. Statistics cannot prove
  membership. The current Viewer draws directly, so membership alone cannot
  explain a missing pixel. Check the section binding, draw, output and readback.
- For `execution-snapshot/2` match instance and geometry generations as well as
  slots and section. Distinguish counts before and after Append from Finalize's
  output bucket. Only compare samples at matching boundaries.
- To [compare](../comparison.md) a standalone Detailed package against a
  courtyard replay, choose `--publication initial` or `--publication unchanged`.
  This limits the questions to counts, Work and resources.
  The comparator accepts `courtyard-benchmark` measurements. The reader can also
  verify `viewer-window` reports, which the comparator rejects as unsupported.
  This limitation does not invalidate a verified window report.
