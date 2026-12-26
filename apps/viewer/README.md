# Origo Viewer

The standalone Viewer opens the First World sculpture courtyard in a Win32 window by default.
The scene has a standing torus, blocks and spheres on three plinths, and a paved ground. The
initial camera looks across the courtyard at an angle. Left-drag to orbit, middle- or right-drag
to pan, and scroll to zoom. **Reset camera** restores the initial view. The property panel captures
pointer input over its controls.

Select a sculpture in the list to edit its position, visibility, or section colors. The courtyard
uses ambient light and one shadowless directional light. Clear **Directional light** to compare
against unlit base colors. **Read GPU** requests a fresh probe group. In **Inspect graphs**, select
**Output source** to see which scene submission produced the color used by the last output.

The amber block makes one turn every 16 seconds. Selecting it holds its current pose so you can
edit its translation; selecting another instance resumes playback from that pose. Clear
**Animate sculpture** to keep it paused regardless of selection. To reproduce a pose, launch with
`--animation-time 2`. The Viewer starts paused at two seconds. Re-enable playback to resume.

Pass `--raster-fixture` to open the unlit two-instance fixture. Select **Right**, enter **5** in the
**X** translation field, and choose **Apply**. The mesh moves, the last edit shows a 112-byte upload,
and the GPU readback reports Right's transformed point at `(6, 2, 3, 1)` while Left stays at
`(-1, 2, 3, 1)`. Use **Raster enabled** to hide the selected instance, or pick **Default**, **Red**,
or **Green** for either section.

## Window frame pacing

The Viewer starts at most 60 frames per second by default. Pass `--window-fps 30` to change the
limit or `--window-fps uncapped` to remove it. The option accepts a positive integer rate or
`uncapped` once per windowed run, including fixed shots and the raster fixture. Presentation
and GPU availability can still limit throughput.

`--vsync on` (the default) requests FIFO presentation. `--vsync off` requests Immediate
presentation, which allows tearing. It does not remove the frame limit or guarantee that
Present will return immediately. The mode stays fixed across resizes. Vulkan needs surface
support for Immediate and enabled present fences; DXGI needs tearing support. If the selected
adapter cannot meet the request the Viewer reports the reason instead of changing modes or
adapters. Neither option needs profiling. Offscreen actions reject both options.

Input wakes the window without advancing the next frame. Minimizing pauses drawing and animation
while outstanding submissions settle. Restoring starts a new interval without catching up.
For automated pacing and VSync checks, see [Viewer window frame pacing](tests/README.md#window-frame-pacing).

## Inspect generated geometry work

Without `--geometry-work`, the Viewer only draws the scene. Use `--geometry-work auto` or
`--geometry-work 8` for statistics. Use `--geometry-work detailed:auto`, `detailed:8` or
`detailed:0` for the fixed reference, compact list and per-item GPU checks. The same options
apply to windows and `--capture-offscreen`. In a window, the Statistics or Detailed checkbox
toggles requests. The panel shows the latest submission separately from the last delivery.
Choose **Follow item** to track the selected instance generation and section across Append
reordering. The panel reports absence if the key is missing from the latest effective prefix.
Only the effective prefix was consumed. A missing instance after truncation does not prove
culling. Neither truncation nor a skipped observation changes the direct draws.
Explicit capacity cannot exceed the scene's material map capacity: 25 for the courtyard
or 4 for the raster fixture. The Viewer checks this before opening the window.

`--work-budget <bytes>` limits outstanding work readbacks (two groups, 96 bytes for statistics
or 8192 bytes for Detailed by default). On a fixed `--courtyard-shot`, add
`--geometry-work detailed:auto --work-budget 3248 --work-poll-interval 2` to defer collection
until the next submission. The first full courtyard observation occupies the budget. The next
submission still runs the same computation but reports `BudgetFull`: its counts are unknown.
Collection also runs during retries and shutdown. `--window-diagnostics` logs the original view,
scene and output points, and any complete evidence from a rejected observation.

For a fixed `--capture-offscreen` shot with `--geometry-work detailed:...`, add
`--export-detailed <new-directory>` to save one JSON file per delivered scene sequence.
The [offline Capture tools](../../src/devtools/capture/README.md#archive-viewer-detailed-work)
can package and independently check each file after the Viewer exits. The option leaves
the work request, readback budget and polling schedule unchanged. A rejected delivery
with complete evidence can produce a file even when the Viewer exits with an error.

## Correlate window submissions

In a window build with `-DORIGO_BUILD_CAPTURE=ON`, pass `--capture-submissions` to log
each scene submission with its own output, presentation, Work counts and graph durations.
This adds CPU bookkeeping and JSON output. It requests no Work or GPU timing. Missing
counts and durations are null. Use `--window-diagnostics` alongside it to compare with
the original receipts. See [submission checks](tests/README.md#submission-evidence).
Offscreen runs and display measurements reject this option.

### Read a running Viewer

On Windows, explicitly add `--capture-live` to an interactive `--capture-submissions`
run to share read-only summaries with processes in your Windows logon. This grants
access to **all eligible local processes in that logon**. Leave it off for private
work. No Profiler, archive writer or MCP service is required.

```powershell
& "$build/Develop/origo-viewer.exe" --backend vulkan --capture-submissions --capture-live
```

From a second terminal at the checkout root, use Windows CPython and select the
exact endpoint printed by the Viewer or returned by `list`. Keep the same endpoint
and the two primary IDs to revisit a submission.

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

The client checks the server PID and Windows session. The local named pipe restricts
opening to the logon SID and checks the peer's user and Windows session before replying.
Endpoint names are public routing information. Discovery verifies candidates individually
and never switches to another Viewer. The service accepts one request per connection,
with a 256-byte request, a 4 KiB reply limit, a 500 ms peer I/O timeout and at least
50 ms between connections. A busy or closed endpoint can be unavailable.

The `origo.viewer-live/1` response identifies the Viewer, backend, build, Run and device
generation. `latest` and `show` read one primary scene submission with its related
output, presentation, Work counts and timings at the published cutoff. Pending or absent
observations retain their original state. Only the last 64 indexed rows are shared.
An expired range has unknown coverage. A lookup never follows a recycled slot, changes
selection, starts an observation or exports data.

An interactive measurement restricts the endpoint to `status` from the pending start
through collection. **Stop sharing** withdraws the endpoint for this Viewer run.
Closing the Viewer also withdraws it. Already delivered data stays with its reader.
Exit codes are 0 for success, 1 for unavailable transport, 2 for invalid input or
reply, 3 for access denied or measurement restrictions, 4 for expired coverage,
5 for no match, 6 for a stale or mismatched identity, 7 for a key conflict and
8 for a full job table.
See [live checks](tests/README.md#live-submission-queries).

### Share an investigation selection

In **Investigate**, select a retained submission, choose **Scene graph** or
**Output graph**, then click **Share selection**. The reference fixes the Run,
scene publication, primary and related output IDs, selected graph and any
recorded section. Selecting a later submission leaves the share unchanged.
Each new share replaces the previous revision. **Unshare** withdraws that
reference. It does not delete copies or revoke access to the live history.

With Capture IO enabled, click **Save ref** to write a new
`origo-selection-<Run>-<revision>/selection.json` in the working directory.
This also works without a live endpoint. To preserve evidence, separately use
**Hold** if results are pending, **Freeze** and **Export frozen** on the same
submission. A reference alone reserves no storage and requests no GPU work.

With `--capture-live`, a reader can also retrieve the same selection.

```powershell
python -B -I -S $client shared $endpoint
python -B -I -S $client --json shared $endpoint
```

`shared` returns exit 5 before sharing or after withdrawal. An existing
reference still returns exit 0 with `coverage: expired` once it leaves the
online index. A local Hold can outlive that index. The reference grants no
freeze, export or editing capability.

Use the [offline reader](../../src/devtools/capture/README.md#return-an-investigation-report)
to return a report to the Viewer working directory. **Open report** checks the
current shared revision and its frozen evidence before navigating. The panel
labels an expired live row and keeps the report at its original cutoff.
Invalid or missing files leave the investigation selection unchanged. Saving
and opening files run synchronously between operations outside measurement.

### Request one Detailed observation

To let processes in the same logon request extra GPU work, add both
`--capture-work-ready` and `--capture-live-work` to a shared Statistics window.
Preloading alone keeps the endpoint read-only.

```powershell
& "$build/Develop/origo-viewer.exe" --backend vulkan --geometry-work auto --capture-submissions --capture-live --capture-work-ready --capture-live-work
```

In another terminal select this Viewer and choose a fresh positive 64-bit decimal
key. The last two arguments below allow ten seconds and up to 64 KiB for the
Detailed group. They do not change scene capacity, culling or the host budget.

```powershell
$client = "tools/capture/live.py"
$endpoint = Read-Host "Viewer endpoint"
$key = Read-Host "New request key"
python -B -I -S $client --json status $endpoint
python -B -I -S $client observe $endpoint $key 10000 65536
$reply = python -B -I -S $client --json job $endpoint $key | ConvertFrom-Json
$reply.job
if ($reply.job.phase -in "queued","waiting","recording","submitted") {
    python -B -I -S $client cancel $endpoint $key $reply.job.id
}
```

All eligible clients share the same keys and cancellation rights. After a lost
reply, query `job` on the **same endpoint** first. A matching `observe` returns
the existing job without extending its deadline. Changing either limit conflicts.
The table holds 16 active or retained jobs. Terminal results expire after 30 s.
After that, an absent key cannot prove the request never ran. Never automatically
resend it. Cancellation checks both key and job ID.

A successful exchange reports the current job phase. Follow `queued`, `waiting`,
`recording` or `submitted` until `complete`, `rejected`, `cancelled`, `expired` or
`failed`. Only a complete job reports counts. The host checks the next attempt
against the current offer and can refuse a busy local reservation or an insufficient
byte limit. Compatible readers share one observation. The timeout (1–60000 ms)
starts on admission and continues while minimized. An observation never forces a
frame. Stopping a reader leaves submitted GPU storage under normal settlement.
Measurement restricts all job commands and consumes pending requests without replay.

### Freeze and export a live submission

Build the Windows Viewer with Capture and Capture IO. Start it in a trusted,
writable working directory. Adding `--capture-live-export` grants **all eligible
processes in this logon** the right to retain submissions and write packages there.
The grant is independent of `--capture-live-work`. Add both grants and preload
Detailed if clients should also be able to request an observation.

```powershell
& "$build/Develop/origo-viewer.exe" --backend vulkan --geometry-work auto --capture-submissions --capture-live --capture-live-export
```

From another terminal, choose a fresh key for each command. The example uses
101 and 102. Run the block together while the selected row is still available.

```powershell
$client = "tools/capture/live.py"
$endpoint = Read-Host "Viewer endpoint"
function Read-ViewerJob($key) {
    do {
        $reply = python -B -I -S $client --json job $endpoint $key | ConvertFrom-Json
        if ($reply.status -ne "ok") { throw "Cannot check job $key" }
    } while ($reply.job.phase -in "queued","writing")
    if ($reply.job.phase -ne "complete") { throw $reply.job.decision }
    $reply.job
}
$row = (python -B -I -S $client --json latest $endpoint | ConvertFrom-Json).evidence
python -B -I -S $client freeze $endpoint 101 10000 $row.operation $row.primary.submission
if ($LASTEXITCODE) { throw "Check freeze key 101 before retrying" }
$snapshot = Read-ViewerJob 101
python -B -I -S $client export $endpoint 102 10000 $snapshot.freezeId
if ($LASTEXITCODE) { throw "Check export key 102 before retrying" }
$published = Read-ViewerJob 102
$published | Select-Object directory, freezeId, operation, submission, sequence, point, cutoff
```

- `freeze` selects the exact operation and primary submission on this endpoint.
  The host briefly holds the row and freezes the available evidence at its next
  service boundary. Check the returned cutoff. Pending and missing data stay
  that way. To include a future Detailed observation, wait for its completion
  and pass that job's operation and submission. An evicted row can no longer be frozen.
- Two versions can be retained for 30 seconds each. The freeze job ID identifies
  the version. The same request key returns the same result without extending
  retention. All operations share the 16 job slots and the 1–60000 ms timeout range.
- `export` takes only the freeze ID after the key and timeout. A single background
  writer saves a new `origo-live-<run>-<export-job-id>` directory under the Viewer's
  initial working directory. There are at most 16 write attempts per session.
  An active writer can return `busy`. Only a completed export returns a directory.
  Keep the receipt and use [both readers](tests/README.md#live-submission-queries)
  to inspect the package after exit. Publication alone does not verify its contents.
- Query the job after a lost reply. A failed write can leave an unpublished
  directory. To retry explicitly, use a new export key with the same unexpired
  freeze ID. The writer checks cancellation, deadline and revocation before
  staging and again before publication. An admitted publication runs to completion.
  A measurement cannot start during a write. Requests refused by the measurement
  lock must be made again explicitly.

### Investigate a submission

Open **Investigate** in a window started with `--capture-submissions`. Enter a scene
sequence or its primary submission ID and press **By sequence** or **By ID**.
**Latest** selects the current scene once. **From profiler** reads the selected
sample when available. Navigation leaves the editor, camera and Profiler selection
alone. The viewport continues to show the live scene.

- **Bookmark** stores the identity in one of four session slots. **Open bookmark**
  reports an expired scene if its evidence has left the 64-entry history.
- **Hold** keeps one submission and its incoming results across eviction. **Release**
  drops that reference. **Freeze** takes a snapshot at the current evidence cutoff.
  It stays unchanged when you select another scene or receive a late result.
- With `ORIGO_BUILD_CAPTURE_IO=ON`, **Export frozen** saves the snapshot in
  `./origo-execution-<run>-<sequence>-<cutoff>` between operations. The package
  contains execution identities, status, available timings, counts and any retained
  Work keys. Live graph inspector data stays in memory.
- **Next graphs** requests diagnostics for one future scene and its own output.
  Use **Open graphs** to inspect them. A missing output stays missing.
- Start with `--capture-submissions --geometry-work auto --capture-work-ready`
  to preload the Detailed programs while running Statistics. **Next Detailed**
  requests an upgrade for the next attempt only. The host still settles the
  request if you hide the panel. Reopen it and use **Open Work** to select the
  bound submission while retained.
- Before **Next Detailed**, optionally select one resource. **Counts around
  Append** reads the same 16-byte range before and after the in-place update.
  The two rows show tested instances, passed instances, requested items and
  invalid inputs. **Counts before Finalize** reads only the updated counts.
  **Bucket after Finalize** shows requested, effective, dropped and overflow.
- The host requires Detailed and every selected header. The pair uses two
  separate slots on one submission. A reservation refusal keeps Statistics
  unless another reader independently needs Detailed. The panel and the
  `work-once` event show the latest complete result. A frozen
  [scene snapshot](../../src/devtools/capture/README.md#execution-snapshot2)
  retains four 32-bit words per delivered header at its cutoff.

During a fixed Profiler measurement you can still look up evidence and release a
held reference. The investigation panel disables **Hold**, **Freeze**, **Export
frozen**, **Next graphs** and **Next Detailed**. A refused export does not run
when the measurement ends. Use **Export frozen** again to save the original snapshot.

See the [paired window check](tests/README.md#investigation-panel) for a reproducible example.

## Interactive profiler

In a profiling-enabled build, use **Profiler** beside the scene name to open or hide
the summary. Recording starts off unless you pass `--profile-window cpu|graph|all`.
**Recording** applies CPU scopes, counters and GPU settings on the next operation.
**Selected** accepts one exact pass name per graph, including all occurrences.
Leave a graph blank to skip it. Hover over the configuration version to compare
the request with the last published operation. **Stop** keeps the history readable.
The separate **Inspect graphs** control enables continuous graph inspection and
requests a GPU probe. The profiler can retain a single graph independently.

Each summary row shows its source operation and age in operations. Left-click a row
to hold its source. Right-click to expand the history and hold the highest available
value on that track. The tooltip identifies the peak operation. **Expand** opens
up to 1024 recent operations. The range shows the actual time covered.
Toggle **Submission** / **Host Time** to
see stalls. Hover to preview, release a left drag to hold, then step with the
arrow keys. Zoom with the wheel, pan with the middle button and double-click to
enlarge one track. Drag the top edge to resize. **Freeze** keeps the selected
cutoff, **Hold** returns to the original and **Live** follows new operations.
The viewport and summary stay live throughout.

The identity line below the tracks belongs to the selected operation. **Focus details**
hides the tracks to give the tabs more space. Use it on short windows, where the
history and details share the same area. **Show history** restores the tracks.

- **CPU** shows elapsed time and self time. Expand a scope to see its direct children.
  Hover for raw ticks. Incomplete scopes keep their measured span where possible.
- **Observation** shows **Fixed Rate** with the target in Hz or **Uncapped**, followed by
  the selected operation's measured **Host Interval**. The first recorded start has no
  preceding interval. **Event Wait** sums the actual time and calls spent waiting for
  window events. It can be zero or include several early wakes. Decode and delivery are
  included in Poll. Neither host starts nor presentation returns measure display refresh.
- **Scene GPU** and **Output GPU** show measured pass bodies. Select a pass to hold
  its execution. Sorting and switching to **Timeline** keep the same pass selected.
  **Clock and submission** shows the graph ticks, clock, collection time and actual
  timing mode. Uncovered ticks include work outside the measured bodies.
- **Counters** lets you pin up to three unique operation counters to the expanded
  history. Hover a track for its full value and unit. **Unpin** and **Clear pins**
  only change the display.
- **Work** shows the request, capacity, observed counts and eligibility for statistics.
  A zero effective count is valid but has no per-item cost. **BudgetFull** leaves
  the counts unknown. A failed validation keeps diagnostic counts out of statistics.
- **Identity** links the scene view and color to the output and presentation result.
  A skipped acquisition leaves the scene available without an output submission.

### From a pass time to its commands

Open **Scene GPU** or **Output GPU**. The inspector appears on the right. In a
narrow window, use **Inspect graph** and **GPU times** to switch panes. Try the
courtyard with `--geometry-work detailed:8 --profile-window all --animation-time 0`:

1. Hold a scene sample and choose **Focus details**. If the graph is unavailable,
   the inspector explains why. Any available barrier counts are graph totals.
2. With recording on, choose **Record next graph**. The next eligible execution of
   that role gets a separate identity. **Jump** selects it; **Release** drops the
   extra reference. A skipped acquisition leaves an output request pending. The
   original selection stays in place until you jump. This action leaves probe,
   geometry work and timing settings unchanged.
3. Select **Consume work**. **Recorded** shows its dispatch, access indices, resource
   ranges and synchronization. Click a node label to locate its interval, or the
   arrow to expand it. **Plan** shows resource lifetimes and access versions.
   **Compare** separates the base plan, resolved plan and recorded transitions,
   including extra capture work. Scroll to the top of the inspector to switch modes.
4. Use **Color output** and **Scene source** to follow a verified Scene Color
   between the two submissions. Each graph keeps its own selected pass.
5. **Track pass** adds one history track. Matching uses the scene, graph role,
   name, kind and zero-based occurrence. Missing, ambiguous and untimed instances
   leave gaps. Use **Show history** to see them. **Time selected** explicitly
   changes the next operation's GPU recording to just that occurrence on that
   graph. CPU recording stays unchanged.

### Measure a window

Open **Profiler** and choose **Measure**. Configure the anchor, warm-up count,
member count (up to 300), attempt limit, deadline in milliseconds and required
channels. The panel checks pin and snapshot space before starting. **Selected**
uses targets set in **Recording**. To include geometry work, launch with
`--geometry-work auto` for statistics or `--geometry-work detailed:8` for details
and leave observation enabled in the scene controls.

**Start measurement** takes effect on the next complete operation. Its deadline
runs from the operation start, after frame pacing and slot checks. Earlier input
cannot consume that budget. With zero warm-up, the next matching operation
becomes the first member. The Viewer temporarily enables CPU scopes and
counters with the chosen timing mode. It keeps collecting while the panel is
hidden. **History** returns to investigation.
Changing the recording configuration, switching work observation, resizing,
minimizing or rebuilding the swapchain ends the current window. The previous
recording settings return after collection unless replaced by a new request.

In **Review**, click **P50**, **P95** or **Max** to inspect the actual member at
that rank. **Missing & excluded** selects the first gap and filters the member
list. Zero effective items stay in the item distribution and drop out of the
per-item cost. **Identity and view** shows submission keys and the camera.
**Export JSON** saves the sealed report, including partial results from a stop
or deadline. Enter a new `.json` path or leave it blank for a generated name
in the working directory. An existing file blocks the write. The snapshot
remains available for retry until you choose **New measurement** or exit.

For automated profiler checks, measurement report schemas and offline report verification,
see [Viewer measurement reports and window profiling](tests/README.md#measurement-reports-and-window-profiling).

## Build and run

From the repository root on Windows, with the VS 2026 toolchain:

```powershell
cmake --preset windows-vs2026-x64 -B build/viewer-standalone `
    -DORIGO_BUILD_VIEWER=ON -DORIGO_BUILD_HUB=OFF `
    -DORIGO_DEPLOY_D3D12_DEBUG_LAYER=ON
cmake --build build/viewer-standalone --config Develop --target origo-viewer
.\build\viewer-standalone\Develop\origo-viewer.exe
.\build\viewer-standalone\Develop\origo-viewer.exe --backend d3d12
.\build\viewer-standalone\Develop\origo-viewer.exe --raster-fixture
```

Use the `windows-x64` configure preset for VS 2022. Both Windows presets enable Hub.
Disable Hub when configuring a standalone Viewer.
`open-vs.bat viewer` already does this in a separate build directory and opens the
Viewer workspace with `origo-viewer` as its startup target.
Keep at least one RHI backend enabled; `--backend` defaults to Vulkan when built, otherwise D3D12.
Use `--list-adapters` to see the candidate IDs and `--adapter` to select a specific device.
An explicit UUID or LUID must identify one adapter across the entire list, including rejected
candidates. If GPUs share a UUID, select the intended device by its unique LUID when available.
Shader containers in `shaders/SceneShaders/` and `shaders/DevtoolsOverlay/` are resolved
relative to the executable. Keep both directories next to the executable along with the
`D3D12/` deployment when that backend is built.

For an offscreen-only Viewer, use the same standalone configure command in a fresh
directory with `-DORIGO_BUILD_VIEWER_WINDOW=OFF`. Keep Hub disabled.
Build the same `origo-viewer` target and pass an explicit action such as
`--list-adapters` or `--measure-offscreen`. This build only needs the scene shaders
and the selected backend. It omits the window host, ImGui and Graph Inspector.

## Verification

See [Running Origo checks](../../TESTING.md) for Core, Extended and full-regression Acceptance
runs, and [Viewer tests](tests/README.md) for Viewer test runners, image baselines, frame pacing
checks, profiling benchmarks, measurement reports and device acceptance.
