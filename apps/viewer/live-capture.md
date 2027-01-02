# Investigate and share Viewer submissions

Use **Investigate** to follow one scene submission through output and presentation.
You can [save a selection and snapshot](#share-a-selection-and-return-a-report) locally
or [let another process read the running Viewer](#read-a-running-viewer).

## Start a local investigation

Use the [Viewer build instructions](README.md#build-and-run) with `ORIGO_BUILD_CAPTURE=ON`.
Run the following from the repository root in PowerShell. The Windows preset includes
Capture IO for file exchange. This launch keeps the live endpoint closed.

```powershell
$build = "build/viewer-capture"
cmake --preset windows-vs2026-x64 -B $build -DORIGO_BUILD_HUB=OFF -DORIGO_BUILD_CAPTURE=ON
cmake --build $build --config Develop --target origo-viewer
$viewer = (Resolve-Path "$build/Develop/origo-viewer.exe").Path
& $viewer --capture-submissions --geometry-work auto --capture-work-ready
```

`--capture-submissions` adds CPU bookkeeping and JSON output. It links each scene to its
output, presentation, Work counts and graph durations. It makes no request for Work or
GPU timing. Missing values stay null. Add `--window-diagnostics` to compare the original
receipts. Offscreen actions and display measurements reject `--capture-submissions`.

In **Investigate**, look up a scene by sequence or primary submission ID. **Latest**
selects the current scene once. **From profiler** reads the selected sample without
moving the Profiler selection, editor or camera.

| Control | What it keeps |
|---|---|
| **Bookmark** | An identity in one of four slots. **Open bookmark** can report expiry after the 64-entry history rolls over. |
| **Hold** | One submission and its incoming results, even after eviction. **Open held** revisits it. **Release** stops retention. |
| **Freeze** | An immutable snapshot of the evidence available at that cutoff. Freeze again to include later results. |
| **Export frozen** | With Capture IO, a package under `origo-execution-<run>-<sequence>-<cutoff>` in the working directory. Live inspector graphs stay in memory. |

**Next graphs** requests a future scene graph and its own output graph. Use **Open graphs**
to inspect them. A scene that produced no output has no output graph to inspect.

During a fixed Profiler measurement you can look up evidence and release a Hold.
New Holds, freezes, exports, graph requests and Detailed requests are disabled.
Retry a refused action explicitly after measurement. The original frozen version
remains available for export.

## Geometry work and readbacks

The launch above collects Statistics and preloads Detailed programs. In **Investigate**,
use **Next Detailed** to upgrade the next attempt only. Hiding the panel leaves the request
active. **Open Work** selects the resulting submission while it is retained.
For a scripted request, `--capture-work-once 2` selects the second view attempt.

Optionally select one resource before **Next Detailed**.

| Resource | Values |
|---|---|
| **Counts around Append** | Two reads of the same 16 bytes, before and after Append. Each reports tested instances, passed instances, requested items and invalid inputs. |
| **Counts before Finalize** | The updated counts alone. |
| **Bucket after Finalize** | Requested, effective, dropped and overflow. |

The Append pair needs two slots on one submission. If a required reservation fails,
Statistics continues unless another reader needs Detailed. Check the panel or the
`work-once` event. A [frozen scene snapshot](../../src/devtools/capture/wire-format.md#execution-snapshot2)
keeps four 32-bit words per delivered header.

The default [geometry work](README.md#inspect-generated-geometry-work) budget allows two
outstanding groups, 96 bytes for Statistics or 8,192 bytes for Detailed. Preloading
Detailed selects its budget unless overridden. To see deferred collection on a fixed shot,
run the following after closing the interactive Viewer.

```powershell
& $viewer --courtyard-shot overview --geometry-work detailed:auto --work-budget 3248 --work-poll-interval 2
```

The first full readback fills the budget. The next submission still computes the work
but reports `BudgetFull`. Collection also runs during retries and shutdown. A rejected
Detailed result with complete evidence can still produce an `--export-detailed` file
on an offscreen run that exits with an error.

## Share a selection and return a report

1. Select a submission and choose **Scene graph** or **Output graph**. **Share selection**
   fixes the run, publication, primary and related output IDs, graph and any recorded
   section. Moving to another submission leaves this revision unchanged.
2. With Capture IO, click **Save ref** to write `origo-selection-<Run>-<revision>/selection.json`
   in the working directory. The reference reserves no storage. Use **Hold** while waiting
   for results, then **Freeze** and **Export frozen** on the same submission.
3. Use the [offline reader](../../src/devtools/capture/investigation.md#return-an-investigation-report)
   to return a report to the Viewer working directory. Click **Open report** to verify the
   current revision and evidence before navigating. An invalid report leaves the selection
   unchanged. An expired live row still shows the report at its original cutoff.

Saving and opening files run synchronously between operations outside measurement.
A new share replaces the previous revision. **Unshare** withdraws only the reference.
Existing copies and access to the live history remain independent.

## Read a running Viewer

**All eligible local processes in your Windows logon** can read the shared summaries.
Leave `--capture-live` off for private work. It requires an interactive Capture window.
Read-only access works without the Profiler, Capture IO or an MCP service.

In the first PowerShell terminal, use `$viewer` from [setup](#start-a-local-investigation).
Start with read-only access. To [request work](#request-one-detailed-observation) or
[export a snapshot](#freeze-and-export-a-live-submission), use the corresponding launch
command instead.

```powershell
& $viewer --capture-submissions --capture-live
```

For **each new Viewer**, run this block in a second terminal at the repository root
using Windows CPython. Select the exact endpoint printed by Viewer or listed by the client.

```powershell
$client = "tools/capture/live.py"
python -B -I -S $client list
$endpoint = Read-Host "Viewer endpoint"
python -B -I -S $client status $endpoint
$reply = python -B -I -S $client --json latest $endpoint | ConvertFrom-Json
if ($reply.status -eq "ok") {
    python -B -I -S $client --json show $endpoint $reply.evidence.operation $reply.evidence.primary.submission
}
```

Keep the endpoint and both IDs. The response identifies the backend, build, run and device
generation. `latest` and `show` read a scene and related results at the published cutoff.
Pending or absent data stays that way. Only the last 64 indexed rows are shared.
A lookup never changes selection, requests work or follows a recycled slot.

After [sharing a selection](#share-a-selection-and-return-a-report), run
`python -B -I -S $client --json shared $endpoint`. An existing reference can return
exit 0 with `coverage: expired`. Exit 5 means there is no shared reference.

**Stop sharing** or closing Viewer withdraws the endpoint. Readers keep data already
delivered. From a pending measurement start through collection, only `status` is available.

## Request one Detailed observation

To allow other processes in the same logon to request extra GPU work, add
`--capture-live-work` to a shared Statistics window. Preloading Detailed programs
with `--capture-work-ready` alone grants no access.

```powershell
& $viewer --capture-submissions --geometry-work auto --capture-live --capture-work-ready --capture-live-work
```

[Connect to this Viewer](#read-a-running-viewer) in the second terminal. The request below
allows ten seconds and 64 KiB for Detailed work. It leaves the scene capacity, culling and
host budget unchanged. Use a fresh positive 64-bit decimal key.

```powershell
$key = Read-Host "New observation key"
python -B -I -S $client observe $endpoint $key 10000 65536
$reply = python -B -I -S $client --json job $endpoint $key | ConvertFrom-Json
$reply.job
```

Repeat the last two lines while the phase is `queued`, `waiting`, `recording` or `submitted`.
Only `complete` returns counts. Other final phases are `rejected`, `cancelled`, `expired`
and `failed`. To cancel a pending request explicitly, run
`python -B -I -S $client cancel $endpoint $key $reply.job.id`.

Compatible readers share one observation. Viewer may refuse a busy reservation or an
insufficient byte limit. The deadline continues while minimized. A request never forces
a frame. Submitted work still settles after cancellation.

## Freeze and export a live submission

**Start Viewer in a trusted, writable directory.** With Capture IO, `--capture-live-export`
allows every eligible process in the logon to retain submissions and write packages there.
The grant is independent of `--capture-live-work`. Combine the two launch options and
preload Detailed only when clients need both capabilities.

```powershell
& $viewer --capture-submissions --geometry-work auto --capture-live --capture-live-export
```

[Reconnect in the second terminal](#read-a-running-viewer). Choose two distinct fresh
keys, then run the block together before the selected row leaves the history.

```powershell
$freezeKey = Read-Host "New freeze key"
$exportKey = Read-Host "New export key"
if ($freezeKey -eq $exportKey) { throw "Choose different keys" }
function Read-ViewerJob($key) {
    do {
        Start-Sleep -Milliseconds 100
        $reply = python -B -I -S $client --json job $endpoint $key | ConvertFrom-Json
        if ($reply.status -ne "ok") { throw "Cannot check job $key" }
    } while ($reply.job.phase -in "queued","writing")
    if ($reply.job.phase -ne "complete") { throw $reply.job.decision }
    $reply.job
}
$latest = python -B -I -S $client --json latest $endpoint | ConvertFrom-Json
if ($latest.status -ne "ok") { throw "No current submission" }
$row = $latest.evidence
python -B -I -S $client freeze $endpoint $freezeKey 10000 $row.operation $row.primary.submission
if ($LASTEXITCODE) { throw "Check key $freezeKey before retrying" }
$snapshot = Read-ViewerJob $freezeKey
python -B -I -S $client export $endpoint $exportKey 10000 $snapshot.freezeId
if ($LASTEXITCODE) { throw "Check key $exportKey before retrying" }
$published = Read-ViewerJob $exportKey
$published | Select-Object directory, freezeId, operation, submission, sequence, point, cutoff
```

- `freeze` fixes the requested submission at the next service boundary. Check the returned
  cutoff. To include a Detailed result, wait for it and use that job's operation and
  submission IDs. Viewer retains up to two versions for 30 seconds each.
- `export` takes a freeze ID. A single writer saves `origo-live-<run>-<export-job-id>`
  under the initial working directory. The session allows 16 write attempts. Only a
  completed export returns a directory. Keep the receipt and [verify the package](tests/capture.md#live-submission-queries)
  with both readers after exit.
- A failed write can leave an unpublished directory. Retry with a new export key and the
  same unexpired freeze ID. Cancellation, expiry and revocation are checked before staging
  and publication. Once admitted, publication runs to completion. A measurement cannot
  start during a write.

## Job limits and client errors

All eligible clients share 16 job slots, request keys and cancellation rights.
Timeouts range from 1 to 60,000 ms starting at admission. Terminal jobs expire after
30 seconds. Measurement blocks job commands and consumes pending requests without replay.

After a lost reply, query `job` by key on the **same endpoint**. An identical request
returns the retained job without extending its deadline. Changing its parameters conflicts.
An absent key after expiry cannot prove the request never ran. Never resend automatically.

| Exit | Meaning |
|---|---|
| 0 | Successful exchange. Check the job phase separately. |
| 1 | Transport unavailable. |
| 2 | Invalid input or reply. |
| 3 | Access denied or measurement restriction. |
| 4 | Expired coverage. |
| 5 | No match. |
| 6 | Stale or mismatched identity. |
| 7 | Conflicting key. |
| 8 | Busy or no job slot available. |

The `origo.viewer-live/1` client verifies the server PID and Windows session. The local
named pipe restricts access by logon SID and verifies the peer's user and session.
Endpoint names are public routing information. Discovery never switches to another Viewer.
The service accepts one request per connection, up to 256 bytes in and 4 KiB out, with
a 500 ms peer I/O timeout and at least 50 ms between connections.

See [submission checks](tests/capture.md#submission-evidence),
[panel checks](tests/capture.md#investigation-panel) and
[live queries](tests/capture.md#live-submission-queries).
