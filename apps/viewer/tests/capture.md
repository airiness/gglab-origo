# Viewer Capture tests

Use the [Develop build](README.md#build-and-run) with `ORIGO_BUILD_CAPTURE=ON`
and the Viewer window enabled. Keep Capture IO for file handoff. Use
[device setup](README.md#select-a-device) for desktop and per-adapter checks.
For interactive usage see [Viewer investigation](../live-capture.md).

| Verify | Run |
|---|---|
| Publication and settlement | [Submission evidence](#submission-evidence) and [one-shot Work](#one-shot-work) |
| Immutable cutoffs | [Frozen execution handoff](#frozen-execution-handoff) and [scene binding snapshots](rendering.md#binding-inputs) |
| Panel and graph selection | [Investigation panel](#investigation-panel) |
| Independent readers | [Live queries](#live-submission-queries), [selection and reports](#selection-and-report-handoff) and [MCP](#external-mcp-handoff) |
| Measurement isolation and overhead | [Measurement lock](profiling.md#measurement-lock) and [Capture costs](profiling.md#capture-cost-comparisons) |

## Submission evidence

For a targeted build, select `origo-viewer`, `origo-viewer-window-tests` and
`origo-viewer-window-arguments-tests`. The settlement test interleaves three
submissions, reverses Work delivery and checks acquisition skips, failed
presentation and a full Work budget.

```powershell
ctest @tests -R '^origo-viewer-window-(settlement|arguments)$'
python -B apps/viewer/tests/run_window_check.py @device --courtyard `
    --geometry-work detailed:8 --capture-submissions --output "$out/window-submissions"
```

Repeat for each backend and with profiling compiled out. In a profiling build,
replace `--courtyard --geometry-work detailed:8` with `--profiler-graphs` for timed
graphs or `--profiler` to switch recording mid-run.

- Match each `submission-evidence` event to the original publication, output or
  skip, Work and available profile records. Require one `submission-settlement`
  with zero rejected and pending items. Without `--capture-submissions` both events
  must be absent, including in builds with Capture disabled.
- Reconstruct the execution window, profile coverage, retained prefixes and
  evictions from other events. [Live history](../../../src/devtools/capture/investigation.md#live-evidence-index)
  holds 64 submissions and 256 changes within 64 KiB. Eight slots each hold up
  to 64 Detailed Work keys. `history.sceneReservation` reports scene storage separately.
- The controlled test covers graph ownership, color reuse after output completion,
  eviction, generation changes, lost updates, recovery and wrong identities.
  CPU history tests check paging, out-of-order results and byte limits.

## One-shot Work

Viewer accepts `--capture-work-once N` with `--capture-submissions` and Statistics.
It loads Detailed programs at startup and may upgrade only view attempt N
(one-based). A skip, refusal or failure consumes the request. Check the `work-once`
decision, original operation, binding and validated prefix at settlement or
shutdown. Closing before N must report `not-reached`.

The runner selects attempt 2 and compares every delivery with the original Work,
submission and output evidence. The first run uses the default Detailed budget.

```powershell
ctest @tests -R '^origo-(capture-observation|viewer-window-settlement)$'
$once = @("--capture-submissions", "--courtyard", "--geometry-work", "auto", "--capture-work-once")
python -B apps/viewer/tests/run_window_check.py @device @once --output "$out/window-once"
if ($LASTEXITCODE) { throw "One-shot Work failed" }
python -B apps/viewer/tests/run_window_check.py @device @once --work-budget 96 --output "$out/window-over-limit"
```

The second run must keep Statistics throughout. Repeat the first run without
`--capture-work-once` as the ordinary startup control. The controlled window
test checks actual dispatches and buffer copy ranges on resident courtyard
geometry. It holds a completed readback in a one-slot capture pool to force
a reservation refusal before command acquisition. It also checks a one-byte
budget deficit, a failed map, receiver allocation failures and completed
Statistics still awaiting Poll.

### Allocation and reservation checks

Run the ticket handoff and upgrade checks in both MSVC configurations. The
allocation counter spans enqueue through receipt delivery. Check the reported
`_ITERATOR_DEBUG_LEVEL` and require zero allocations after enqueue for a single
ticket, a rejected pair, an admitted pair and reuse after discard.

```powershell
foreach ($variant in 'Debug', 'Develop') {
    cmake --build $build --config $variant --target render-scene-session render-scene-session-allocation origo-viewer-window-tests origo-observation-tests
    ctest --test-dir $build -C $variant -V --no-tests=error -R '^(handoff-render-scene-submission-without-allocation|settle-render-scene-detailed-work|origo-viewer-window-settlement|origo-capture-observation)$'
}
```

The controlled redraw has room for Detailed at 22 descriptors. At 21, or if a
Detailed-only readback allocation fails, the optional upgrade must be refused
before recording. Expect one Statistics submission, 48 bytes in three copies
and no extra wait. Required Detailed work, shared buffer failures, device loss
and recording errors retain their normal failure paths.

Run the same reservation cases with the public scene API on the GPU. The
courtyard checks run independently of the window and Capture build options.

```powershell
ctest @tests -V -R '^origo-viewer-(courtyard-work-(vulkan|d3d12)|window-settlement)$'
```

With 25 visible items, check dispatch counts and Work bytes separately from
the extra 16-byte copy. After reading the earlier bucket, reuse its slot for
counts and verify pass, version, byte range and original submission point.

| Request | Work dispatches |
|---|---|
| Statistics | 3 |
| Granted combined request | 7 |
| Refused required copy | 3 |
| Refusal with a second Detailed reader | 7 |

Expect 48 or 3,248 Work bytes. **Counts around Append** reads one UAV twice
at the same submission point, output first. Each read is 16 bytes. Expect
`[0, 0, 0, 0]` after Clear and `[9, 9, 25, 0]` after Append. The window test
occupies one of two slots, checks refusal of the second reservation, reuses
both slots and fails the second map without exposing a partial pair.

For the control, leave both completed Work groups uncollected. Submit the
same view with no capture request. Detailed computation continues with no
copy pass. The test checks this independent recording, then removes individual
recorded barriers from CPU copies while keeping the plan intact. Look for
`Omit recorded barrier only.` followed by the missing Work counts dependency
from Clear to Append and from Append to Finalize. No invalid commands are sent
to the device. A capture-enabled run alone cannot verify those dependencies.

### Multiple readers and failure paths

With Capture enabled, `origo-viewer-window-settlement` also checks two readers
of one Detailed result. One requests the scene graph and the other requires
graph timing. Expect seven dispatches, six Work copies (3,248 bytes), two
markers and one resolve. A failed timestamp read affects only its reader.
The test backend also reports uncertain execution after enqueue while allocating
a diagnostic fails. Work, timing and the two counts copies must stay isolated.

The device-loss cases freeze a held submission before and after a failed Work
readback. The first snapshot stays pending. The live record and the later
snapshot report failure with the original submission and output identities.
When the second readback group fails, the first group's result must survive
even if a validation callback throws. Both Append tickets remain isolated.

For command attribution, compare Statistics capacities 8 and 9 at identical
dispatch dimensions, then select the two 32-triangle caps of the same cylinder.
The captured first indices must be 192 and 288. The test changes just the
Finalize capacity in a copy of the recording and deletes each decisive field
in turn. Missing values must stay unknown. Run `origo-rendergraph-execution`
alongside this test to check a slot exchange between equal-length bindings.

## Frozen execution handoff

The window settlement fixture holds a scene after `NotReady`, evicts it from
a one-entry history and alternates timing and Work delivery. The earlier version
must never acquire later results or an output. Repeat with profiling compiled out.

Enable Capture IO to write both versions and link **Export frozen** into the
windowed Viewer. To retain the six packages, use a fresh directory.

```powershell
$dir = New-Item -ItemType Directory -Path "$build/held-$(Get-Date -Format yyyyMMdd-HHmmss-fff)" -ErrorAction Stop
& "$build/Develop/origo-viewer-window-tests.exe" "$build/Develop/shaders/SceneShaders" --snapshots $dir.FullName
if ($LASTEXITCODE) { throw "Snapshot export failed" }
foreach ($version in "timing-a", "timing-b") {
    python -I -B -S "$build/capture-reader.pyz" "$($dir.FullName)/$version"
    if ($LASTEXITCODE) { throw "Invalid snapshot $version" }
}
```

The [archive checks](../../../src/devtools/capture/tests/README.md#frozen-executions)
also cover nonempty ranges, independent graphs, relocation and tampered origins.

### Correlating saved host and reader records

[check_capture_handoff.py](check_capture_handoff.py) reads saved records only.
Run it from the repository root with a trusted reader built from the same source.
Keep each process in a separate directory. A Run, operation, graph, submission,
scene or color number can recur in another process. Keep full decimal identities
and save the command, process ID, backend, deployed program hashes, diagnostics
and exit status alongside each record.

For the fixed overview use `--execution-receipts --courtyard-shot overview`
with `--capture-offscreen`. Match the chosen producer and observation options.
The default Mesh capacity is the full map count. Add `--capacity 0` for
`--mesh-capacity 0`, or `--statistics` for Statistics at the selected capacity.

```powershell
$check = "apps/viewer/tests/check_capture_handoff.py"
python -E -B -S $check receipts $log --backend $backend --adapter $adapter --producer mesh --strict-validation
if ($LASTEXITCODE) { throw "Viewer receipts failed" }
```

Each publication must match both execution receipts and the scene and composite
graphs. The color export's producer pass is local to the scene graph. An output
dependency identifies the primary execution. Neither establishes a GPU group
count. Use [the Hub reader](../../hub/tests/check_mesh_handoff.py) on the whole
Hub log to keep each visit and its releases separate.

Keep the native runtime details. Vulkan requires the loader and device API
versions. For D3D12, save the original command as a JSON argument array next
to the log (for example `mesh.command.json` for `mesh.log`) or pass the original
absolute executable path with `--viewer`. The requested and loaded SDK versions
must agree. The reader compares the recorded core path to the executable's
`D3D12/D3D12Core.dll` using Windows path rules, even after relocation. Verify
the original files separately against the run's deployment hashes.

Window submission evidence requires Direct. The window argument tests exercise
the rejection of Mesh with `--capture-submissions` before device setup. For a
lit Direct courtyard with automatic Statistics and authorized live export, retain these
files in `$records` from one explicitly selected process.

| File | Source |
| --- | --- |
| `host.json` | Launched process integer `pid`, `backend` and exact emitted `endpoint` |
| `status.json`, `show.json` | Live CLI JSON for that endpoint and chosen primary operation and submission |
| `mcp.json` | Read-only MCP `show_submission` structured result for that same pair |
| `online.json`, `offline.json` | Negotiated MCP tool names in a `tools` array per session |
| `unshared.json` | MCP `shared_selection` result with status `not-found` for the private panel |
| `freeze.json`, `export.json` | Completed live job replies for that submission and frozen ID |
| `selection.json` | Saved reference or an explicitly labeled local lookup reference for the exported pair |
| `inspect.log`, `reader.json` | Successful `origo-capture inspect` and `capture-reader.pyz` output on the exported package |
| `opened.json` | Read-only MCP `open_snapshot` structured result, omitting the opaque handle |

Use just the live query and freeze/export capabilities, without Detailed or
report access. Select a settled pair while it is still retained. Live query
cutoffs can advance independently of the frozen cutoff. A local reference does
not establish that anyone shared a selection from the panel.

History positions count notifications. The reader walks the native publication,
output and Work events in order. Each append and eviction advances the position.
An acquire skip updates the row once. A submitted output updates it at binding
and again at presentation, which can follow a retry. Work updates a retained row
when delivered. A delivery after eviction may still update a held copy.

Live snapshots are published between ticks. Without timing tickets the next
tick drains every settled row before polling or submitting more work. A missing
drain can therefore rule out an intermediate position. Deliveries pending at
shutdown count toward final settlement after live access has been revoked.
The reader checks each reported eviction watermark, the final position and
the notifications possible between reads. A successful query and freeze must
see the settled pair before eviction. A private panel reply describes only its
own head. With additional profile projection the reader checks necessary lower
bounds. It does not reconstruct unreported profile activity or exact timestamps.

```powershell
$reader = "$build/capture-reader.pyz"
python -E -B -S $check direct $package $records $log --reader $reader --backend $backend --adapter $adapter --strict-validation
if ($LASTEXITCODE) { throw "Direct handoff failed" }
python -E -B -S $check snapshot $package $records --reader $reader
if ($LASTEXITCODE) { throw "Offline handoff failed" }
```

The snapshot check only needs the last three rows of files. It checks agreement
with the frozen evidence even when presentation failed. Neither check samples
screen pixels. In a top-level Windows engine build with Viewer window, Capture,
Capture IO and testing enabled, build `origo-snapshot-tests` and run CTest
`origo-viewer-capture-handoff` for CPU controls. This uses the packaged MCP
operation without SDK transport or a running Viewer.

## Investigation panel

Use both Capture options and the [selected device](README.md#select-a-device).
Set `$io` to the [offline tools build](../../../src/devtools/capture/README.md#build-the-offline-tools)
when repeating the handoff with independent readers.

```powershell
$output = "$out/investigation"
python -B apps/viewer/tests/check_investigation.py @device --profile --output $output `
    --snapshot-tools "$build/Develop/origo-capture.exe" "$build/capture-reader.pyz"
if ($LASTEXITCODE) { throw "Investigation failed" }
Get-ChildItem "$output/query/scene-*" -Directory | ForEach-Object {
    python -I -B -S "$build/capture-reader.pyz" $_.FullName
    if ($LASTEXITCODE) { throw "Invalid snapshot: $($_.Name)" }
}
```

| Resource option | Expected evidence |
|---|---|
| Omitted | No resource published |
| `--resource counts` or `--resource bucket` | One Finalize boundary |
| `--resource append-counts` | Adjacent versions, four zero input words and output matching nonempty Work on the same submission |

Each header covers 16 bytes at offset zero. Run with `--profile` to select a
recorded Profiler sample. Repeat without it on a build with profiling compiled out.

- Start query and control windows at the same fixed courtyard pose with Statistics,
  Detailed programs ready, 60 Hz and VSync on. Compare the first 500 scene and
  output submissions, camera, edit selection, animation, uploads and probes.
- Check bookmark 436 after selecting 480 and eviction with and without a Hold.
  After the paired prefix, request a graph pair and one Detailed delivery with
  the panel hidden. Command sampling must leave the inspector graph pair unchanged.
- Both windows must close with zero pending or rejected items. Keep native logs
  and manifests in `query/` and `control/`. Match frozen Statistics and Detailed
  packages in `query/` to submitted commands, section, Work counters and any
  requested live boundaries.

After exit, `--snapshot-tools` checks relocated copies with both readers. It
matches publication, presentation, graph timings and one-shot Work keys and
rejects crossed output, producer, Work and scene references with fresh digests.
To recheck a sample, pass `1` for a profiled producer or `0` otherwise.

```powershell
python -I -B -S src/devtools/capture/tests/check_snapshot.py "$io/Release/origo-capture.exe" `
    "$io/capture-reader.pyz" "$output/query" --window 1
```

## Live submission queries

The CPU tests run the production client against a small live index over a
cross-process pipe. They cover key conflicts, stale cancellation IDs, bounded
retention, shared readers, expiry and revocation. The settlement test injects
allocation failures during Work delivery after GPU completion.

```powershell
ctest @tests -R '^origo-viewer-(live-.*|window-arguments|window-settlement)$'
```

Repeat on Vulkan and D3D12. Use `--measurement` with profiling enabled.
Omit it for the build with profiling and Capture IO disabled.

```powershell
python -B apps/viewer/tests/check_live_window.py $viewer --backend $backend --adapter $adapter `
    --output "$out/live" --measurement
if ($LASTEXITCODE) { throw "Live query failed" }
python -B apps/viewer/tests/check_live_window.py $viewer --backend $backend --adapter $adapter `
    --output "$out/live-work" --measurement --work
```

The driver compares 500 complete scene/output pairs with and without live sharing.
It checks discovery, lookup, eviction, minimized reads, the native receipt and
revocation. The measurement check requires status-only access, 300 joint members
after two warm-up submissions and resumed access afterwards. Preserve both native
logs and the client replies. These checks verify coverage and ordering.

With `--work`, both arms preload Detailed. Only the shared arm accepts requests.
While minimized it must accept, cancel and expire requests without publishing
another scene. During measurement it must deny new work, progress and cancellation.
Afterwards a one-byte budget must fail. The client disconnects after the first
byte of a valid reply, reconnects by key and checks the retry against exactly one
Detailed delivery, the original submission, graphics point and native Work counts.

### Live package handoff

Set `$io` to the [offline tools build](../../../src/devtools/capture/README.md#build-the-offline-tools).
Enable Capture and Capture IO in both Viewer builds. Disable both profiling
options in the second build.

```powershell
$unprofiled = Read-Host "Unprofiled Viewer build directory"
$readers = @("--snapshot-tools", "$io/Release/origo-capture.exe", "$io/capture-reader.pyz")
python -B apps/viewer/tests/check_live_window.py $viewer --backend $backend --adapter $adapter `
    --output "$out/live-export" --measurement --work @readers
if ($LASTEXITCODE) { throw "Profiled export failed" }
python -B apps/viewer/tests/check_live_window.py "$unprofiled/Develop/origo-viewer.exe" `
    --backend $backend --adapter $adapter --output "$out/live-unprofiled" @readers
```

The test freezes a Statistics row while minimized and forces a directory collision.
It checks the old version after eviction, refusal during measurement, an explicit
retry and exactly one published package per successful job. With Work enabled it
also freezes the single Detailed delivery, checks the two-version limit and
independently verifies consumption. Without Work it checks observation denial.
After the Viewer exits, the test moves each package, matches it to the native
scene and output receipts and runs both readers. Keep `private`, `shared` and
`moved` together. The empty collision directory in `shared` is intentional.

### Selection and report handoff

Reuse `$io` and `$unprofiled` from [live package handoff](#live-package-handoff).
Add `--file-only` with a fresh output path to check navigation and both readers
without an online endpoint.

```powershell
$tools = @("$io/Release/origo-capture.exe", "$io/capture-reader.pyz")
python -B apps/viewer/tests/check_handoff.py $viewer @tools --backend $backend --adapter $adapter `
    --output "$out/handoff" --profile
if ($LASTEXITCODE) { throw "Profiled handoff failed" }
python -B apps/viewer/tests/check_handoff.py "$unprofiled/Develop/origo-viewer.exe" @tools `
    --backend $backend --adapter $adapter --output "$out/handoff-unprofiled"
```

The driver checks the first 500 publications against a control. It shares scene
436, selects 480, queries a third scene, verifies a changed manifest is refused,
then opens the original report before and after Hold release. It also shares a
Detailed section and changes the editor selection before opening the report.
After shutdown it moves both reports and matches their evidence to the original
receipts. Keep the control, handoff logs, references and both moved reports.

### External MCP handoff

Build the [MCP adapter](../../../src/devtools/capture/mcp.md#build-the-adapter)
in the separate `$io` tree using a second terminal. Back in the test session,
keep `$adapter` as the GPU ID. The Core check uses the system Python. The stdio
check runs the real SDK against the CPU snapshot producer and live pipe test host.

```powershell
ctest @tests -R '^origo-capture-mcp-tools$'
$python = "$io/mcp-env/Scripts/python.exe"
$mcpBundle = (Resolve-Path "$io/capture-mcp.pyz").Path
& $python -I -B tools/capture/tests/check_mcp.py $mcpBundle "$io/capture-reader.pyz" `
    "$build/Develop/origo-snapshot-tests.exe" --stdio --host "$build/Develop/origo-viewer-live-tests.exe"
```

For each backend, repeat the [selection check](#selection-and-report-handoff)
with the MCP bundle in a separate process.

```powershell
$tools = @("$io/Release/origo-capture.exe", "$io/capture-reader.pyz")
& $python -B apps/viewer/tests/check_handoff.py $viewer @tools --backend $backend `
    --adapter $adapter --output "$out/handoff-mcp" --profile --mcp $mcpBundle
```

Repeat with `--file-only` and a fresh output directory. Compare the two
`mcp-*.json` transcripts with the saved selections, moved reports and native
receipts. The live case must discover the specific session, read the shared
reference and query a different submission without moving the user's cursor.
Both cases return the report through MCP and use the ordinary Viewer button
and independent offline reader for verification.
