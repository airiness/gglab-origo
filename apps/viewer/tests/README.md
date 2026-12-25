# Viewer tests

These checks cover Viewer window interaction, offscreen publication and world fixtures,
courtyard image baselines, frame pacing and VSync, CPU/GPU profiling benchmarks, measurement
reports and device acceptance. See [Origo Viewer](../README.md) for usage and build options,
and [Running Origo checks](../../../TESTING.md) for Core, Extended and full-regression
Acceptance runs. Run commands from the repository root.

## Command output

The standalone Viewer flushes standard output before reporting success. A write or flush
failure returns 1 and reports the error on standard error. Existing failure and skip codes
take precedence. The Hub uses the in-process Viewer entry point and handles its own output.

Build `origo-viewer` and run `ctest -R '^origo-viewer-command-output$'` with the build
directory and configuration. This Core test redirects `--help` to writable and read-only
file handles and checks that a bad argument keeps its original diagnostic. It needs no GPU.
Window tests still require both exit code 0 and a final `complete` event with status `passed`.

## Submission evidence

Enable `ORIGO_BUILD_CAPTURE` and `ORIGO_BUILD_VIEWER_WINDOW` in the Viewer build.
The window settlement test interleaves three submissions, reverses Work delivery
and checks acquisition skips, failed presentation and a full Work budget.

```powershell
cmake --build $build --config Develop --target origo-viewer origo-viewer-window-tests origo-viewer-window-arguments-tests
ctest --test-dir $build -C Develop -R '^origo-viewer-window-(settlement|arguments)$' --output-on-failure --no-tests=error
python -B apps/viewer/tests/run_window_check.py --viewer "$build/Develop/origo-viewer.exe" --backend vulkan --courtyard --geometry-work detailed:8 --capture-submissions --output "$build/window-submissions"
```

Repeat with a fresh output directory for each backend and with profiling compiled out.
In a profiling build, replace `--courtyard --geometry-work detailed:8` with
`--profiler-graphs` for timed graphs or `--profiler` to switch recording during the run.
The checker pairs each `submission-evidence` event with the original publication, output
or skip, Work and available profile records. It requires one `submission-settlement`
with zero rejected and pending items. Its [live history](../../../src/devtools/capture/README.md#live-evidence-index)
keeps up to 64 submissions and 256 changes within a 64 KiB summary budget. Eight
separate slots hold up to 64 Detailed Work keys each. Scene projections have
a separate fixed reservation reported as `history.sceneReservation`. The checker reconstructs the
execution window, profile coverage, effective prefixes and evictions from the other
events. Omit `--capture-submissions` to check that both events stay absent, including
in builds with Capture disabled.

The controlled test checks graph ownership, color reuse after output completion,
source eviction, generation changes, lost updates, recovery and wrong identities.
Run the CPU history tests for filtered paging, out-of-order results and byte limits.

## One-shot Work

A Capture-enabled window accepts `--capture-work-once N` with
`--capture-submissions` and Statistics. N is a positive, one-based view attempt.
This explicitly loads the Detailed programs at startup and uses the normal
Detailed budget unless overridden. Only the selected attempt may upgrade.
A skip, refusal or failure never moves the request to a later view. The
`work-once` event at settlement or shutdown includes the decision, original operation, successful
binding if any, and the validated effective prefix. Closing before the selected
attempt reports `not-reached`.

The checker flag below selects attempt 2. It compares every delivered mode and
the one-shot list with the original Work, submission and output evidence.
Use a fresh output directory for each adapter, backend and build.

```powershell
cmake --build $build --config Develop --target origo-viewer origo-viewer-window-tests origo-observation-tests
ctest --test-dir $build -C Develop -R '^origo-(capture-observation|viewer-window-settlement)$' --no-tests=error --output-on-failure
python -B apps/viewer/tests/run_window_check.py --viewer "$build/Develop/origo-viewer.exe" --backend vulkan --capture-submissions --courtyard --geometry-work auto --capture-work-once --output "$build/window-once"
python -B apps/viewer/tests/run_window_check.py --viewer "$build/Develop/origo-viewer.exe" --backend vulkan --capture-submissions --courtyard --geometry-work auto --capture-work-once --work-budget 96 --output "$build/window-over-limit"
```

The second run must keep Statistics throughout. Repeat the first run without
`--capture-work-once` as the ordinary startup control. The controlled window
test checks actual dispatches and buffer copy ranges on resident courtyard
geometry. It holds a completed readback in a one-slot capture pool to force
a reservation refusal before command acquisition. It also checks a one-byte
budget deficit, a failed map, receiver allocation failures and completed
Statistics still awaiting Poll.

Run the ticket handoff and upgrade checks in both MSVC configurations. The
allocation counter spans enqueue through receipt delivery. Check the reported
`_ITERATOR_DEBUG_LEVEL` and require zero allocations after enqueue for a single
ticket, a rejected pair, an admitted pair and reuse after discard.

```powershell
foreach ($config in 'Debug', 'Develop') {
    cmake --build $build --config $config --target render-scene-session render-scene-session-allocation origo-viewer-window-tests origo-observation-tests
    ctest --test-dir $build -C $config -V --no-tests=error -R '^(handoff-render-scene-submission-without-allocation|settle-render-scene-detailed-work|origo-viewer-window-settlement|origo-capture-observation)$'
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
cmake --build $build --config Develop --target origo-viewer-work-tests origo-viewer-window-tests
ctest --test-dir $build -C Develop -V --no-tests=error -R '^origo-viewer-(courtyard-work-(vulkan|d3d12)|window-settlement)$'
```

With 25 visible items, expect 3, 7, 3 and 7 Work dispatches for Statistics,
a granted combined request, a refused required copy and a refusal with a
second Detailed reader. The 48 or 3,248 Work bytes exclude the extra 16-byte
copy. After reading the earlier bucket, the same slot must accept a counts
capture. Check the pass, version, byte range and original submission point.

The same courtyard tests then capture **Counts around Append**. Expect two
16-byte reads of one UAV at a single submission point. The test reads the
output first, then the input. The expected values in pass order are
`[0, 0, 0, 0]` from Clear and `[9, 9, 25, 0]` from Append. The window settlement
test also occupies one of two slots, checks refusal of the second reservation,
reuses both slots, and fails the second map without exposing a partial pair.

For the control, leave both completed Work groups uncollected. Submit the
same view with no capture request. Detailed computation continues with no
copy pass. The test checks this independent recording, then removes individual
recorded barriers from CPU copies while keeping the plan intact. Look for
`Omit recorded barrier only.` followed by the missing Work counts dependency
from Clear to Append and from Append to Finalize. No invalid commands are sent
to the device. A capture-enabled run alone cannot verify those dependencies.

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

With Capture enabled, the window settlement fixture holds a scene whose acquisition
returned `NotReady`. A second view evicts it from a one-entry live history. The fixture
alternates GPU timing and Work delivery and checks that the earlier version never
acquires later results or an output. It also runs without Profiler support.

Enable `ORIGO_BUILD_CAPTURE_IO` as well to write both versions from the controlled
host. With both Capture options enabled, the windowed Viewer also links the archive
writer for **Export frozen**. To keep the six packages for inspection, use a fresh
directory in a Develop build.

```powershell
$dir = New-Item -ItemType Directory "$build/held-executions"
& "$build/Develop/origo-viewer-window-tests.exe" "$build/Develop/shaders/SceneShaders" --snapshots $dir.FullName
python -I -B -S "$build/capture-reader.pyz" "$dir/timing-a"
python -I -B -S "$build/capture-reader.pyz" "$dir/timing-b"
```

The [archive checks](../../../src/devtools/capture/README.md#hold-and-freeze)
also cover nonempty ranges, independent graphs, relocation and tampered origins.

## Live submission queries

Build the Windows Viewer with Capture and testing enabled. Test the read model and
real cross-process pipe independently of the GPU. The pipe test runs the production
client against a host with a small real index and controls the fixture over stdin.
The live tests also cover key conflicts, stale cancellation IDs, bounded retention,
shared readers, expiry and revocation. The settlement test injects allocation
failures into the real Work delivery path after the GPU has completed.

```powershell
cmake --build $build --config Develop --target origo-viewer origo-viewer-live-tests origo-viewer-window-arguments-tests origo-viewer-window-tests
ctest --test-dir $build -C Develop -R '^origo-viewer-(live-.*|window-arguments|window-settlement)$' --no-tests=error --output-on-failure
```

For a desktop check, use an explicit adapter and a fresh output directory. Repeat
for Vulkan and D3D12. Include `--measurement` with Profiling enabled. Omit it for
the build with Profiling and Capture IO disabled.

```powershell
python -B apps/viewer/tests/check_live_window.py "$build/Develop/origo-viewer.exe" --backend $api --adapter $adapter --output $fresh --measurement
python -B apps/viewer/tests/check_live_window.py "$build/Develop/origo-viewer.exe" --backend $api --adapter $adapter --output "$fresh-work" --measurement --work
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

For live package handoff, build the writer with `ORIGO_BUILD_CAPTURE_IO=ON` and
build `origo-capture` in a separate reader-only tree with both backends disabled.
Use a clean working directory per run. Repeat for each backend. Use the second
command with the writer enabled and Profiling disabled.

```powershell
cmake --build $io --config Release --target origo-capture
$readers = @("--snapshot-tools", "$io/Release/origo-capture.exe", "$io/capture-reader.pyz")
python -B apps/viewer/tests/check_live_window.py "$build/Develop/origo-viewer.exe" --backend $api --adapter $adapter --output "$fresh-export" --measurement --work @readers
python -B apps/viewer/tests/check_live_window.py "$unprofiled/Develop/origo-viewer.exe" --backend $api --adapter $adapter --output "$fresh-unprofiled" @readers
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

Use the same Windows desktop and Capture IO builds as above. The reader and
inspector can come from the backend-free Release build. Use a fresh output
directory per configuration and adapter. Add `--file-only` to exercise the
same navigation and both report readers with the live endpoint disabled.

```powershell
$tools = @("$io/Release/origo-capture.exe", "$io/capture-reader.pyz")
python -B apps/viewer/tests/check_handoff.py "$build/Develop/origo-viewer.exe" @tools --backend $api --adapter $adapter --output "$fresh-handoff" --profile
python -B apps/viewer/tests/check_handoff.py "$unprofiled/Develop/origo-viewer.exe" @tools --backend $api --adapter $adapter --output "$fresh-handoff-unprofiled"
```

The driver checks the first 500 publications against a control. It shares scene
436, selects 480, queries a third scene, verifies a changed manifest is refused,
then opens the original report before and after Hold release. It also shares a
Detailed section and changes the editor selection before opening the report.
After shutdown it moves both reports and matches their evidence to the original
receipts. Keep the control, handoff logs, references and both moved reports.

### External MCP handoff

Build the [MCP adapter](../../../src/devtools/capture/README.md#external-mcp-adapter)
and use its dedicated Python environment. Keep the Viewer and SDK in separate
processes. The Core test needs only the system Python. The stdio check below
uses the real SDK, the CPU snapshot producer and the live pipe test host.

```powershell
cmake --build $build --config Develop --target origo-snapshot-tests origo-viewer-live-tests origo-viewer
ctest --test-dir $build -C Develop -R '^origo-capture-mcp-tools$' --no-tests=error --output-on-failure
& $python -I -B tools/capture/tests/check_mcp.py $adapter "$io/capture-reader.pyz" `
    "$build/Develop/origo-snapshot-tests.exe" --stdio --host "$build/Develop/origo-viewer-live-tests.exe"
```

For each backend, use the same desktop and validation settings as the
[selection check](#selection-and-report-handoff). Here `$adapter` is the
MCP bundle and `$device` is the explicit GPU selector.

```powershell
$tools = @("$io/Release/origo-capture.exe", "$io/capture-reader.pyz")
& $python -B apps/viewer/tests/check_handoff.py "$build/Develop/origo-viewer.exe" @tools `
    --backend $api --adapter $device --output $fresh --profile --mcp $adapter
```

Repeat with `--file-only` and a fresh output directory. Compare the two
`mcp-*.json` transcripts with the saved selections, moved reports and native
receipts. The live case must discover the specific session, read the shared
reference and query a different submission without moving the user's cursor.
Both cases return the report through MCP and use the ordinary Viewer button
and independent offline reader for verification.

## Investigation panel

Use a Windows desktop, a Develop build with the Viewer window and both Capture
options enabled, and an explicit adapter from the selected backend. Enable Vulkan
synchronization validation or deploy the D3D12 Debug Layer. Start with a new output
directory for each run.

```powershell
cmake --build $build --config Develop --target origo-viewer origo-capture
python -B apps/viewer/tests/check_investigation.py --viewer "$build/Develop/origo-viewer.exe" `
    --backend $backend --adapter $adapter --profile --output $output `
    --snapshot-tools "$build/Develop/origo-capture.exe" "$build/capture-reader.pyz"
Get-ChildItem "$output/query/scene-*" -Directory | ForEach-Object {
    python -I -B -S "$build/capture-reader.pyz" $_.FullName
    if ($LASTEXITCODE) { throw "Invalid snapshot: $($_.Name)" }
}
```

Add `--resource append-counts` for the two sides of one update. The checker
requires adjacent versions, four zero input words and an output matching the
nonempty Work delivery on the same submission. Use `--resource counts` or
`--resource bucket` to inspect a single Finalize boundary. Each header covers
16 bytes starting at offset zero.
Omit the option to check that a plain request publishes no resource.

Run once with `--profile` to verify selection from a recorded Profiler sample.
Repeat without that flag on a build with both profiling switches off. The runner
launches a query window and a control window with identical startup options:
fixed courtyard pose, Statistics, Detailed programs ready, 60 Hz and VSync on.
It compares the first 500 scene and output submissions, camera, edit selection,
animation, uploads and probes. It checks the 436 bookmark after selecting 480,
then verifies eviction with and without a Hold. Only after the paired prefix
does it request a graph pair and a single Detailed delivery with the panel hidden.
Both windows must close successfully with no pending or rejected evidence.
`query/` and `control/` contain the native logs and manifests. The query directory
also contains the frozen Statistics and Detailed packages. The Detailed export
must agree with the submitted commands, section and Work counters. When a resource
was requested, the checker compares the frozen boundaries to the live delivery.
Command sampling alone must leave the original inspector graph pair unchanged.

`--snapshot-tools` runs the native and isolated Python readers on relocated copies
after both processes exit. It matches the primary and output with the publication,
actual presentation and graph timings, verifies the one-shot Work keys, and
rejects crossed output, producer, Work and scene references with fresh digests.
The tools can come from a separate build with only Capture IO enabled. To repeat
the handoff on an existing sample, pass `1` for a profiled producer or `0` otherwise.

```powershell
python -I -B -S src/devtools/capture/tests/check_snapshot.py "$io/Release/origo-capture.exe" `
    "$io/capture-reader.pyz" "$output/query" --window 1
```

## Window and offscreen checks

The window checker uses the two-instance fixture to drive the camera and property controls, compare
GPU probes with their scene and output submissions, and exercise two resizes, minimize, restore,
and close. It waits for a new generation to present at each requested size and again after restore.
It saves a native validation log and a JSON manifest with shader and executable hashes.
Pass `--window-pixels` to also sample the Win32 window's composed client image. Each backend needs
a new output directory.

```powershell
python -B apps/viewer/tests/run_window_check.py `
    --viewer build/viewer-standalone/Develop/origo-viewer.exe --backend vulkan `
    --window-pixels --output build/viewer-standalone/window-vulkan
python -B apps/viewer/tests/run_window_check.py `
    --viewer build/viewer-standalone/Develop/origo-viewer.exe --backend d3d12 `
    --window-pixels --output build/viewer-standalone/window-d3d12
ctest --test-dir build/viewer-standalone -C Develop -R 'origo-viewer-(window-settlement|courtyard-(assembly|animation))' --output-on-failure
```

Add `--courtyard` to either Python command, with a fresh output directory, to verify the default
courtyard. The checker starts it at a fixed pose to check shared mesh residency, the ring opening,
and lit and unlit section colors. Then it edits the amber block, plays and pauses the animation,
and checks that the GPU pose follows the same instance without re-uploading geometry.
Add `--geometry-work detailed:auto` to verify every consumed section against the original
geometry and the pose of its submission, including all six Amber sections before and after
the edit. With `detailed:8` the checker verifies only the retained prefix.

Pass `--offscreen-check` to run the fixed GPU scene sequence without a window.

The check creates two instances sharing one geometry and two materials. It publishes both, moves
Right, and publishes again without an edit. Twelve GPU probes must match the original submission,
object identities, material colors, and expected point transforms. The Right edit must upload
exactly 112 bytes; the no-edit publication must upload 0 bytes. Two output readbacks must each match
all 35 background pixels. The program emits the evidence as `ORIGO_VIEWER` JSON lines, and only
reports success after explicit session and device shutdown.

For reproducible checks from a separate working directory, enable Khronos synchronization validation
or the D3D12 Debug Layer and save the complete native log and evidence manifest:

```powershell
python -B apps/viewer/tests/run_offscreen_check.py `
    --viewer build/viewer-standalone/Develop/origo-viewer.exe --backend vulkan `
    --strict-validation --output build/viewer-standalone/evidence-vulkan
python -B apps/viewer/tests/run_offscreen_check.py `
    --viewer build/viewer-standalone/Develop/origo-viewer.exe --backend d3d12 `
    --strict-validation --output build/viewer-standalone/evidence-d3d12
```

Each output directory must be new. Strict mode fails if the requested validation layer is not
active. The GPU-enabled CTest cases run the same evidence checks without requiring validation-layer
installation, and report a skip if there is no suitable adapter.

### Offscreen execution receipts

The [controlled replay tool](../../../src/devtools/capture/README.md#viewer-replay)
uses `--execution-receipts` with `--capture-offscreen` or `--measure-offscreen`.
Viewer emits an `execution-run` before device selection, the selected device and
runtime, then one `execution-attempt` per call to submit a view. Numeric receipts
are buffered across the measured batch and printed after it finishes or unwinds.
An abrupt termination can leave only a prefix. Existing commands omit the flag
and keep their normal output.

`origo-viewer-offscreen-retry` uses the controlled RHI device with Vulkan shaders.
It rejects a submit and separately holds one descriptor until recording fails.
Both cases must publish the same logical step once with a new operation after
cancellation. An unknown submit outcome stops the run. With profiling enabled,
the test also rejects the first measured submission after a successful warmup.
Immediate cancellation and cancellation during close set `settled` to true.
Device loss during cancellation leaves it false. All three retain the warmup
submissions and stop without a replacement member.

For explicit GPU acceptance, build `origo-capture-replay` and use a fresh directory
for each backend. The test driver accepts an explicit UUID for Vulkan or LUID for
either backend. Use a deployed debug layer for strict D3D12 validation.

```powershell
$b = "build/windows-vs2026-x64"
$adapter = Read-Host "Adapter UUID or luid"
python -B -I -S tools/capture/tests/check_viewer_replay.py "$b/capture-replay-Develop.pyz" --backend vulkan --adapter $adapter --strict-validation --output "$b/check-viewer-replay"
```

The driver checks repeatability of the fixed inputs, a Detailed diagnostic,
a zero-capacity variant and, when available, two full measurement windows.
It also exercises missing hardware, an image write failure after submission,
unsettled cancellation, stale graph identities and an altered member set.

### First World offscreen check

Run `--world-check` for the First World pixel fixture. It submits geometry and depth through
the scene graph, then composites and reads the 128 × 96 output in a separate submission.
It checks shared geometry, material overrides, instance and camera edits, and reverse-Z
with both draw orders. A separate lit fixture checks ambient and directional shading, mirrored
and nonuniform transforms, and interpolated normals. Reversing the light must change pixels
without a scene-table or geometry upload.

Use the same runner commands above with `--world` and fresh evidence directories. This check
also loads `ClearGeometry.orsc`, `Geometry.orsc` and `Composite.orsc` from the deployed
`shaders/SceneShaders/` directory. The Viewer budgets 128 KiB for shared geometry, including
its address directory and space for mesh replacement. The first draw clears the buffer and
uploads each mesh once. Window and offscreen captures use the same budget.
The `origo-viewer-courtyard-work-*` tests separately check an exact fit at
74,944 bytes and rejection of a 74,928-byte buffer.
The GPU-enabled CTest entries are `origo-viewer-world-vulkan` and `origo-viewer-world-d3d12`.

### Binding inputs

Build `origo-viewer` and `origo-viewer-work-tests` with the enabled GPU backends.
From the repository root, run the following commands with your build directory.

```powershell
cmake --build $build --config Develop --target origo-viewer origo-viewer-work-tests
ctest --test-dir $build -C Develop -V --no-tests=error -R '^origo-viewer-(binding-inputs|world)-(vulkan|d3d12)$'
```

The world check samples the last requested probe section across a transform edit.
The binding tests use a separate one-instance scene. They collect two Detailed results
after switching geometry slots, then publish a resident checkpoint and three overrides.
Setting the default explicitly, clearing it and switching to another material must
upload 0, 0 and 32 bytes of table updates. Each edit advances acceptance once.

The Python runner reads the producer's diagnostics after shutdown, moves its temporary
test files and checks the original publication, selected section and GPU consumption.
It removes one input or edit at a time and changes both sides of the comparison with
fresh digests. The temporary files are specific to this test. The checks run with
Capture, profiling and the window disabled as well.

With the Viewer window, Capture and Capture IO enabled, check the same scene via
the [execution snapshot](../../../src/devtools/capture/README.md#execution-snapshot2)
path. The extended cases export two cutoffs for each of six publications, evict
the first live row before settlement, release Holds, relocate the files after
producer exit and run both readers. They check missing inputs, an edit gap and
contradictory packages with recomputed digests.

```powershell
cmake --build $build --config Develop --target origo-viewer-work-tests origo-capture
ctest --test-dir $build -C Develop -V --no-tests=error -R '^origo-capture-snapshot-scene-(vulkan|d3d12)$'
```

For an explicit device, append `--adapter $adapter` to a work-test invocation,
including `--bindings`, `--cost` and `--check-cost`. Use a LUID from the current
boot or a unique Vulkan UUID. The test emits the created device as a Viewer
event and fails if the requested adapter cannot run the test. An unqualified
CTest run can still pick a different device.

To retain and review the same twelve packages, use a fresh output directory,
the validation environment for the backend, and a Release reader build in `$io`.
The producer checks the original submission points and the independent sample.
The reader tests use disposable copies and reject mixed runs.

```powershell
python -B apps/viewer/tests/run_binding_inputs.py "$build/Develop/origo-viewer-work-tests.exe" `
    $backend "$build/Develop/shaders/SceneShaders" --adapter $adapter --snapshots $output
if ($LASTEXITCODE) { throw "Binding input check failed" }
python -I -S -B src/devtools/capture/tests/check_snapshot.py "$io/Release/origo-capture.exe" `
    "$io/capture-reader.pyz" $output --recorded-scene
if ($LASTEXITCODE) { throw "Scene snapshot review failed" }
```

## Courtyard image baseline and acceptance

### Courtyard image baseline

Capture the fixed 960 × 720 courtyard views from both an actual Win32 client and the offscreen
composite. `overview` uses the front oblique camera at 0 seconds. `reverse` uses a higher view
from the other side at 2 seconds. `reverse-edited` keeps that camera and time and moves only the
amber block off its plinth. The window shot has no overlay, camera input, or live animation.
The native capture checks submission, delivery, counts and array sizes. Use the Python
capture runner for an independent comparison of each triangle, material and vertex position.

The [Detailed archive checks](../../../src/devtools/capture/README.md#archive-viewer-detailed-work)
also verify the handoff after the producer exits. The invalid courtyard shader tests exercise
the same export with a bad section, a short index block, an unknown status and a wrong sequence.
To include both archive readers, pass `--archive-tool <origo-capture>` and
`--archive-reader <capture-reader.pyz>` to `run_invalid_courtyard_work.py`.

```powershell
$viewer = "build/viewer-standalone/Develop/origo-viewer.exe"
foreach ($backend in "vulkan", "d3d12") {
    $evidence = "build/viewer-standalone/courtyard-$backend"
    python -B apps/viewer/tests/run_courtyard_capture.py --viewer $viewer `
        --backend $backend --strict-validation --output $evidence
    python -B apps/viewer/tests/run_courtyard_capture.py --viewer $viewer `
        --backend $backend --strict-validation --reference "$evidence/manifest.json" `
        --output "$evidence-repeat"
}
```

Run on an active Win32 desktop without resizing the capture windows. The runner writes RGB8 sRGB
PNGs, native validation logs, camera and phase inputs, actual submission points and graph snapshots,
and executable, shader, and image hashes. It requires identical no-edit repeats per path.
`--reference` compares exact RGB hashes on the same adapter and driver; it is not a cross-device
image criterion. Keep the Win32 desktop configuration unchanged when comparing window images.
The window/offscreen comparison allows differences from window composition.

### Recorded shader inputs

With scene graph diagnostics enabled, the courtyard checker reads the registered
fields on the recorded commands. It resolves the named views through the same
pass's access list, follows the Work counts UAV from Clear through Append to
Finalize, checks the recorded culling flag, capacities and bucket version,
and compares every draw's instance, section, first index and vertex count to
`courtyard_reference.py`. The program and variant IDs are decimal strings.
Commands without a registered layout have no `inputs` entry. These fields are
part of the graph diagnostics. Frozen execution packages still contain the
submission summary and selected Work keys.

Build `origo-rendergraph-execution-tests` and `origo-viewer`. Run the following
for each supported backend and adapter, using a fresh evidence root. All three
capacities dispatch one Finalize group. The controlled graph test also swaps two
equal-size view slots and checks that an invalid layout cannot change submission.

```powershell
ctest --test-dir $build -C Develop -R '^origo-rendergraph-execution$' --output-on-failure --no-tests=error
foreach ($capacity in 0, 8, 25) {
    python -B apps/viewer/tests/run_courtyard_capture.py --viewer $viewer `
        --backend $backend --adapter $adapter --strict-validation --offscreen-only `
        --geometry-work "detailed:$capacity" --output "$evidence/$backend-$capacity"
    if ($LASTEXITCODE) { throw "Courtyard command check failed" }
}
```

Omit `--offscreen-only` on a Windows desktop to check both paths together.

Use `--courtyard-shot overview|reverse|reverse-edited` to open one shot. Add
`--capture-offscreen <image.ppm>` to write a full sRGB PPM without opening a window.

### Device acceptance

CTest can auto-select devices. To qualify a specific backend and adapter against an existing
[window and offscreen baseline](#courtyard-image-baseline), use an active Windows desktop,
Khronos synchronization validation for Vulkan and the deployed Debug Layer for D3D12. Set
`$adapter` to the listed UUID or `luid:<16 hex digits>`, `$reference` to the corresponding
same-driver manifest and `$out` to a fresh directory:

```powershell
$viewer = "$build/$config/origo-viewer.exe"
$backend = "vulkan"  # or d3d12
& $viewer --backend $backend --list-adapters
```

```powershell
if (!$adapter -or !$out -or !$reference -or (Test-Path $out) -or
    !(Test-Path -LiteralPath $reference -PathType Leaf)) {
    throw "Check adapter, output directory and reference manifest"
}
$device = @("--viewer", $viewer, "--backend", $backend, "--adapter", $adapter, "--strict-validation")
python -B apps/viewer/tests/run_offscreen_check.py @device --output "$out/publication"
if ($LASTEXITCODE) { throw "Publication failed" }
python -B apps/viewer/tests/run_offscreen_check.py @device --world --output "$out/world"
if ($LASTEXITCODE) { throw "World failed" }
python -B apps/viewer/tests/run_courtyard_capture.py @device --reference $reference --output "$out/courtyard"
if ($LASTEXITCODE) { throw "Image comparison failed" }
```

### Offscreen courtyard regression

CTest runs all three shots for direct rendering (`origo-viewer-courtyard-capture-*`) and full
consumption (`origo-viewer-detailed-auto-*`). These compare the two cameras and the localized
edit. The other modes use `--offscreen-only --check-shot`: `overview` for both zero capacities,
`reverse` for Detailed 8, and `reverse-edited` for deferred collection. Each still checks the
first frame and its unchanged repeat, scene and output graphs, image and work delivery.
Single-shot checks cannot write or compare baseline manifests. For a window check,
add `--profile-window` to record all passes while keeping the overlay hidden.
Use `--reference` with the unprofiled manifest to compare exact RGB on each path.

Before merging changes to the courtyard, cameras, work generation or delivery, rendering,
or capture tools, rerun the affected modes across all three shots. The full offscreen matrix
below uses a fresh output directory per mode. For image baselines or a new backend or driver,
also run the window and same-device reference checks above.

```powershell
$viewer = "build/viewer-standalone/Develop/origo-viewer.exe"
$modes = [ordered]@{
    direct = @()
    statistics = @("--geometry-work", "0")
    full = @("--geometry-work", "detailed:auto")
    truncated = @("--geometry-work", "detailed:8")
    zero = @("--geometry-work", "detailed:0")
    deferred = @("--geometry-work", "detailed:auto", "--work-budget", "3248", "--work-poll-interval", "2")
}
foreach ($backend in "vulkan", "d3d12") {
    foreach ($mode in $modes.Keys) {
        $options = $modes[$mode]
        python -B apps/viewer/tests/run_courtyard_capture.py --viewer $viewer `
            --backend $backend --offscreen-only --strict-validation @options `
            --output "build/viewer-standalone/matrix/$backend-$mode"
        if ($LASTEXITCODE) { throw "Capture failed: $backend $mode" }
    }
}
```

## Capture cost comparisons

Use `run_capture_costs.py` for a reproducible comparison on a Windows desktop.
Supply the same source tree and matching CMake settings for both builds.
`$build` enables Capture, Capture IO, profiling and the Viewer window.
`$removed` differs only in disabling the two Capture options. Build the same
configuration and shader deployment. The script checks settings, the selected
device, binary and shader hashes, command coverage and all planned members.
Keep the display topology and power policy fixed and record them separately.

| Case | Control | Comparison | Limit unit |
|---|---|---|---|
| offscreen | Capture compiled out | runtime off, same Detailed workload | percent |
| window | Capture compiled out | runtime off, fixed 60 Hz FIFO | ns |
| index | runtime off | index and submission diagnostics | ns |
| panel | index and diagnostics | open investigation panel | ns |
| graph | plain Detailed | record every scene graph | percent |
| copy | record every scene graph | also read both count headers | percent |
| once | plain Detailed | record and copy once in 900 scenes | percent |

Run `check` in Develop with the validation layers installed, then calibrate
and measure with validation off. Use a new directory per phase. The example
uses ten blocks and a 5% investigation threshold. Choose both for the device
and workload before measurement. Use `--config Release` for Release timing.
The threshold is recorded for review. A successful run means the comparison
is complete, without making a budget claim.

```powershell
$common = @("--case", "copy", "--backend", $backend, "--adapter", $adapter,
            "--build", $build, "--removed", $removed)
foreach ($phase in "check", "calibrate", "measure") {
    python -B apps/viewer/tests/run_capture_costs.py @common --phase $phase `
        --blocks 10 --limit 5 --output "$out/$phase"
    if ($LASTEXITCODE) { throw "Capture comparison stopped in $phase" }
}
```

`plan.json` records both modes and their order. The first timed phase repeats
one mode. Each process writes a numbered JSON record beside its native log
or window directory. Recompute `result.json` from those records in index order
with `capture_pairs.compare(rows, "metricNs", blocks)`. Keep aborted attempts
separate and preserve all slow runs.

For a window comparison use the same [device arguments](#window-frame-pacing), `--window-fps 60 --vsync on`
and a new output directory per process. Run each mode with `--validate` first,
then omit it for timing. Use the normal pacing command below for the control,
`--capture-submissions` for indexing with diagnostics, and `--panel` for the
same indexing plus the open investigation panel. The extra native log output
is part of these measurements. Use the nearest-rank P95 over the **combined**
three fixed samples of 120 intervals. Check the entire trace for missing outputs,
retries and waits. Never average segment percentiles.

For the measurement lock check enable both Capture options and profiling.
The script uses a real window under validation. It compares quiet operation,
a summary lookup, disallowed requests, continuous inspection enabled before
Start, and a Profiler graph request. It checks both warm-ups and all 300 members
for extra graphs and probes, then checks polling and timing coverage. Scene
selection and editing stay available. Continuous inspection resumes after
unlock. Single requests need an explicit retry, including export of the original
frozen result.

The window settlement test also holds a GPU probe in flight on a controlled
device. Start must refuse that attempt without changing the recorder. Poll
still delivers the probe, and a fresh Start can then proceed. Pending scene
and output graph requests must be cancelled at the measurement boundary.

```powershell
$device = @("--viewer", $viewer, "--backend", $backend, "--adapter", $adapter)
python -B apps/viewer/tests/check_measurement_lock.py @device --output "$out/measurement-lock"
if ($LASTEXITCODE) { throw "Measurement lock failed" }
```

For a scene-only comparison, use the Develop work test and the scene shaders
from the same deployment. Run each process separately on the same adapter.
Pin the requested device and check the emitted device identity. Use strict backend validation with
`--check-cost` before timing. Disable validation and debugger injection for
`--cost`. The mode only controls traversal of the recorded graph to count commands,
barriers and resources. Set the validation environment separately, as in
`viewer_test_support.validation_environment(backend, True)` and
`viewer_test_support.measurement_environment()`.

```powershell
$bin = "$build/Develop"
& "$bin/origo-viewer-work-tests.exe" $backend "$bin/shaders/SceneShaders" --check-cost copy --adapter $adapter
& "$bin/origo-viewer-work-tests.exe" $backend "$bin/shaders/SceneShaders" --cost copy --adapter $adapter
```

Use `base`, `graph`, `copy` and `once` for plain Detailed, every graph,
every graph with two count copies, and one graph with both copies on measured
scene 451. Each process warms up 120 scenes and collects 900 with two slots.
All modes check 25 effective items, the corresponding check count and the raster totals. The workload excludes
composition and presentation. `Scene cost` fields are scene count, cumulative
nanoseconds to last submission, completion and collection, then deliveries,
extra copies, dispatches, barriers, capture barriers, resources and occupied
slot reuses. The four graph counters are unmeasured in timing runs.

For continuous `graph` and `copy` checks the work test also emits a
`Scene barriers` row per submission after collection. Each row gives the sequence,
total barriers and observation barriers, then the transient buffer names, physical
allocation IDs, barrier counts and source scopes at the first compute write.
`W` denotes a compute UAV write, `R` a compute shader read and `C` a copy read.
`run_capture_costs.py` follows the last role of each allocation across all 120
warm-ups and 900 measured scenes. A newly allocated buffer has no prior use.
On reuse, every previous source must be present exactly once, including when
two compatible buffers trade roles. Check both sides of each count copy.
Only the measured rows contribute to the batch total. A fully reused graph has
39 barriers (43 with both copies). Do not multiply that count by the batch length.
The single `once` recording still requires all 43 barriers. Keep the raw rows
when comparing workloads and report any change in allocation history separately.

Use `capture_pairs.compare(rows, metric, blocks)` for process measurements.
Each row needs a zero-based `index`, a `side`, an identical `workload` value
for the business work, and a positive numeric metric. Run an identical pair
first, then fix the plan and the limit before measuring each change. Alternate
ABBA and BAAB blocks of four new processes. Keep hashes, settings, raw traces
and the actual extra work alongside the rows. The estimator reports B minus A,
percent change relative to A, both orders, and 95% intervals from 10,000
whole-block samples. For continuous rendering use time through completion
divided by the number of units. Keep submission and collection spans separately.

## Window frame pacing

With profiling enabled, record the default window first. Compare explicit limits and uncapped
starts on the same deployment, one process at a time. Repeat with the other backend and a fresh
output path. The driver posts movement to the background window without moving the desktop pointer.

```powershell
$backend = "vulkan"  # or d3d12
$out = "build/pacing-$backend"
$device = @("--viewer", $viewer, "--backend", $backend, "--adapter", $adapter)
python -B apps/viewer/tests/run_frame_pacing.py @device --output "$out/default"
if ($LASTEXITCODE) { throw "Default window failed" }
foreach ($rate in "60", "uncapped") {
    foreach ($vsync in "on", "off") {
        python -B apps/viewer/tests/run_frame_pacing.py @device --window-fps $rate --vsync $vsync `
            --reference "$out/default/summary.json" --output "$out/$rate-$vsync"
        if ($LASTEXITCODE) { throw "Window check failed: $rate-$vsync" }
    }
}
```

`--reference` checks the device, Viewer and shader hashes, courtyard inputs and sample ranges.
It does not compare timings. Check `conditions` separately: the default matches `60` with
`on`. `uncapped` must report a null target, not an implicit change in presentation. Compare
`on` and `off` at the same rate. To repeat the original FIFO-only checks, omit `--vsync`;
`--window-fps 30` also remains available.

The check uses CPU recording with validation disabled. After warmup it samples 120 operations
each before, during and after pointer movement, leaving gaps at the transitions. Keep
`native.log` and `summary.json` together. The summary records the posted input, operation
ranges, median and P95 host intervals, event waits, busy slots and submissions. `allIntervals`
includes warmup and transitions, excluding only the first operation with no predecessor.
`busyIntervals` counts intervals affected by a busy slot; `frameNotReady` counts the individual
failed checks, possibly several per interval. This baseline requires a matching output for
every scene. Each scene submission point must follow the previous output, and each output
must follow its scene. A `window-no-output` event identifies the scene and reports
`acquireSkip` (`timeout`, `not-ready` or `out-of-date`). The first two submissions use
empty slots. Each reuse requires one successful check, plus a retry delay for every busy
check in addition to the frame period. Wait counts alone cannot identify which
message woke the host. Run the separate input and measurement checks below with validation
enabled.

Check the request and the actual mode on every generation; a diagnosed lack of support is not a
successful Immediate run. Record the revision, build, driver and desktop refresh rate, and compare
host intervals, slot checks and event waits rather than inferred display FPS. Use the
[RHI swapchain checks](../../../src/rhi/tests/README.md#swapchain-checks) for native parameters and
retirement, separate from pacing runs.

Separately run the [Hub profiler handoff](../../hub/README.md#verification) with `--cross-backend`
and the [continuous measurement check](#window-profiler-checks-and-archived-exports) with
`--strict-validation --frames 300 --limits` **without** `--window`. Keep the handoff receipts,
reports and native logs; offscreen results have no window pacing or presentation mode.

## Offscreen CPU profiling

Build the Viewer with `ORIGO_BUILD_PROFILING=ON` and `ORIGO_ENABLE_PROFILING=ON`.
Use `--profile-offscreen both` to print one JSON event per attempt. The run publishes
a scene, draws two quads, moves one, repeats without edits and changes the view
without compositing. These are the five attempts in every Viewer mode.
Compare the move and repeat events for the same traversal counts and 112 versus
zero bytes of instance uploads. The scopes report host ticks, including any explicit
wait. The two recording and submission pairs belong to the scene and output scopes.

Use `off` for the fixture alone, `reader` for execution keys alone, `cpu` for scopes,
`counters` for counts without clock reads, or `profile` for both kinds of measurements.
In `both` mode the host also gives a snapshot of the same result to the reader. Each process
owns one run with one graphics queue. Keep IDs local to that run. An absent point
means that the graph has no confirmed business submission.

```powershell
python -B apps/viewer/tests/run_cpu_profile.py --viewer $viewer --backend vulkan `
    --adapter $adapter --strict-validation --output $evidence `
    --scenarios "$build/Develop/origo-viewer-profile-tests.exe"
```

Use a fresh output directory. `--scenarios` runs the rejected edit, graph cancellation
and independent submission in a separate test executable built with `BUILD_TESTING=ON`.
Omit it to check only the shipping Viewer. For D3D12 strict checks, build with
`ORIGO_DEPLOY_D3D12_DEBUG_LAYER=ON`. With profiling compiled out, pass `--removed`
to check the two non-measuring modes and rejection of CPU profiling.

## Continuous offscreen courtyard and overhead

### Continuous offscreen courtyard

Use `--courtyard-shot overview --benchmark-offscreen 240 1000 1080` for 240 warm-up
units and 1,000 measured units at 1920 × 1080. The last argument can also be `1440`
for 2560 × 1440. A unit submits the fixed scene and then composites its color to one
of two rotating targets. The host checks completion before reusing a target and polls
the scene once per unit. It drains the queue and collects outstanding work between
batches. No screenshots, graph snapshots, per-frame logs or presentation are involved.
Optional `--geometry-work` uses the normal two-group budget and must deliver every
observation for the paired comparison.

```powershell
$device = @("--viewer", "build/windows-vs2026-x64/Release/origo-viewer.exe",
            "--backend", "vulkan", "--adapter", $adapter) # UUID or luid:<hex> from --list-adapters
python -B apps/viewer/tests/run_courtyard_benchmark.py @device --validate `
    --warmup 5 --frames 11 --output build/courtyard-check
python -B apps/viewer/tests/run_courtyard_benchmark.py @device --output build/courtyard-noise
```

Use a fresh directory per run. Run validation separately from timing. The second command
runs six pairs of independent processes using the same optimized binary, alternating
AB and BA order. Keep other GPU work idle. The manifest records raw logs, device and
artifact identities, the input digest and batch totals. `submittedNs`, `completedNs`
and `collectedNs` are cumulative host times from the start of the measured batch to
the last output submission, confirmed completion, and final collection. Divide
`completedNs` by `frames` for amortized host time per unit, not GPU time or a frame
percentile. Estimate repeatability from the paired differences before comparing changes.

### Checking recording overhead

In a profiling-enabled build, replace `--benchmark-offscreen` with
`--benchmark-profile <mode>`. Use `counters` or `scopes` to enable one CPU channel,
`both` to enable the two together, and `graph`, `selected` or `all` to add GPU times.
The fixed subset selects Geometry Pass and Composite scene color. Each run reports
aggregate coverage on the benchmark event. There is no measurement window or
per-operation JSON export. Compare batch clocks only when the work matches.

The host audits the last 1,024 operations after the batch clock stops. Longer
runs also check the older half of the history before reuse. Use them for bounded
storage and delivery tests. To exercise backpressure, use
`--geometry-work detailed:auto --work-budget 3248 --work-poll-interval 2`.
This defers work collection while keeping GPU timing delivery active. It changes
the workload and must be excluded from throughput comparisons.

Run the following from the repository root with the same device arguments as
above. Use `--baseline` and `--removed` together to include a pre-instrumentation
Viewer and a matching build with instrumentation compiled out.

```powershell
python -B apps/viewer/tests/run_profile_qualification.py @device --suite check `
    --warmup 4 --frames 16 --output build/profile-check
python -B apps/viewer/tests/run_profile_qualification.py @device --suite compare `
    --work full --blocks 5 --frames 900 --output build/profile-pairs
python -B apps/viewer/tests/run_profile_qualification.py @device --suite soak `
    --frames 32768 --output build/profile-soak
```

The check requires strict validation. The comparison runs five Off pairs, then
two opposite orders per block. Inspect `plan.json`, `noise.json`, `result.json`
and the numbered logs together. Each interval resamples entire blocks, preserving
the paired order. An optional `--no-copy` executable must be an isolated control
that denies all readback reservations while preserving the full Detailed computation.
Its comparison includes changes to synchronization, copies and host processing.

## Measurement reports and window profiling

### Measuring a fixed set of submissions

Build with `ORIGO_BUILD_PROFILING=ON` and `ORIGO_ENABLE_PROFILING=ON`. Select `cpu`
for CPU scopes and counters, `graph` to add both GPU graphs, or `all` to include each
pass body. The normal `--benchmark-offscreen` command keeps measurement disabled.
Use a new `.json` filename in an existing directory for each report.

```powershell
$viewer = "build/windows-vs2026-x64/Develop/origo-viewer.exe"
& $viewer --backend vulkan --courtyard-shot overview --geometry-work detailed:auto `
    --measure-offscreen all 2 300 1080 build/courtyard.json
python -B apps/viewer/tests/run_measurement.py --report build/courtyard.json
```

The `--report` command only needs the script, the JSON file and Python's standard
library. It can run on a machine without a graphics device or an Origo build.
To move a published v3 report with its Run, dictionary, original member set and
history cutoff, use [the offline measurement package](../../../src/devtools/capture/README.md#archive-one-frozen-measurement).
The archive reader distinguishes a valid unsuccessful measurement (exit 3) from
invalid evidence (exit 1). The single-file reader below keeps its original exit codes.

The example drains two warm-up submissions, then measures the next 300 scene
submissions and their composites. Selected GPU timings and requested geometry work
are required. A missing result stays with its original submission. `--profile-budget`
sets the history and snapshot budget in bytes (64 MiB by default, divided equally).
`--profile-deadline-ms` sets an elapsed host deadline including warm-up. The host
checks it at operation and collection boundaries. It still drains submitted work
after sealing the report. A deadline, missing required result, validation failure or
export error produces a nonzero exit code. A `.partial` file is never a published report.

The Viewer writes `origo.measurement/3`. The standalone reader also accepts v2
reports and v1 courtyard reports with the final v1 dictionary. Earlier v1 exports
without the `ui` scope are rejected as `incomplete host dictionary`.
A verified report prints its member count, stop
reason and success flag. Only success returns 0. A valid partial report returns 1;
an invalid file returns 1 with a diagnostic on stderr instead of a verified summary.

The header identifies the host, membership
anchor, warm-up and attempt limits, and separate requirements for primary graph time,
output time and work. Each definition includes its kind, value type and aggregation.
Read 64-bit member IDs, ticks and integer counter values as decimal strings. Floating
point and boolean counters use JSON numbers and booleans. An unavailable counter
has `unavailable` (`missing` or `overflow`) in place of `value`.

Members retain CPU sampling and loss diagnostics, acquisition and presentation,
work settings, reuse waits and barrier counts. `collectedNs` uses the CPU steady
clock. GPU `issue` records admission; `failure` identifies a later read or decode
error. A reserved page keeps its domain and generation even at cutoff. Check GPU
markers in recording order relative to the graph start, using the valid bit width.
`all-commands` uses `nanosecondsPerTick`; `end-of-pipe` uses `ticksPerSecond`.
For legacy native reports the reader derives the stage from the backend. It cannot
recover counter values or reasons omitted by old writers. The `measurement-export`
event reports export time separately.

Each distribution in `summary` has its own count. For example, `sceneNs.p95Operation`
identifies the member behind `sceneNs.p95` within the header's run and dictionary
generation. Sort by value, breaking ties by increasing operation ID, and use the
nearest rank. The maximum refers to the last member in that order. Empty distributions
only have a count. Per-item costs require both measurements and exclude zero work.
Reordering the JSON members preserves all five distributions and their operation IDs.

### Window profiler checks and archived exports

Run the panel, profiler details, profile inspection and graph inspector tests with
CTest. For the actual window, use
`python -B apps/viewer/tests/run_window_check.py --viewer <exe> --backend vulkan
--profiler --geometry-work 3 --window-pixels --output <new-directory>`.
Use `--profiler-graphs` in place of `--profiler --geometry-work 3 --window-pixels`
to exercise linked courtyard views, single-graph requests and the tracked pass
across hiding and reopening the panel.
Use `--profiler-measure` instead to check Start, hidden collection, ranked
member lookup, partial results, a byte-identical retry after a blocked export
and a CPU-only output window.
This check also runs the independent reader with reversed member order.
Use `--profiler-start` to compare one-member measurements with and without a
pointer message between Start and the next operation (5 Hz, 100 ms deadline).

With `--window-diagnostics` the Viewer emits `window-conditions` on creation and each
successful rebuild, even without profiling. Check the backend and adapter against the device
record, and match `generation` and `extent` to the output. A failed creation or rebuild emits
`window-presentation-error` instead of publishing a new generation.

A window measurement copies the generation and extent into `header.workload` when sampling
begins, alongside `framePacing` (`fixed-rate` or `uncapped`), `targetHz` (positive integer or
null), `vsyncRequested` (`on` or `off`) and the actual `presentMode` (`fifo` or `immediate`).
Later resizes leave the saved conditions intact. The Profiler's Observation tab shows the
request and mode next to frame pacing. `run_measurement.py --report` preserves a recorded
FIFO mode without inventing a VSync request for older reports. Earlier reports without
pacing show unknown conditions. Offscreen measurements omit window conditions.

The Core test `origo-viewer-measurement-reports` also checks an unmodified, single-member
Viewer export. To verify it without a build, GPU or window:

```powershell
python -I -S apps/viewer/tests/run_measurement.py --report apps/viewer/tests/viewer-window-fifo-v3.json
```

The archived window was uncapped with FIFO presentation; expect `vsyncRequested=unknown`
and `presentMode=fifo`. For fresh exports use `run_window_check.py --profiler-measure` with
the selected `--vsync` setting to check the saved conditions against the launch and the
generation at measurement start, including exports after a resize.

With recording and diagnostics enabled, inspect retained submissions and the pending count
on close. The window reserves space for 300 measurement members and one independent
selection. The Viewer checks the frame slot before polling so the poll can reclaim
completed GPU timing pages before the next submission. Each `window-profile` row
timestamps the start after this preflight and any required swapchain rebuild.
`hostIntervalNs` measures elapsed time since the previous start, including pauses
and retries. The first recorded operation has a null interval. After warm-up, the
first exported member already has a preceding operation and must include its
interval. Poll, presentation retries, frame slot queries and explicit event waits
accumulate separately until the next start. A busy slot increments `frameNotReady`
without starting an operation.
In the report, `hostTiming.profileDelivery` is part of `hostTiming.poll`. With
counters enabled, the next operation includes reference releases, reclamation and
merges from these polls. Changing the recording configuration discards unassigned
counts. Compare `work.releaseReferenceVisits`, `work.reclaimedEntries` and
`work.mergeVisits` only within the same definition version (now 2).

The window keeps up to eight existing graph records within an independent 8 MiB
payload budget. `sceneGraphRetained` and `outputGraphRetained` indicate which plans
and recordings remain available at shutdown. The corresponding `*GraphBytes` fields
give the admission charge. Reading history never requests diagnostics or issues a
probe. A missing graph leaves its original timing and submission identity available.
The UI-independent selection test is `origo-devtools-profile-inspection`.

The following check compares the four offscreen modes, exercises deadline,
budget and file errors, then minimizes, restores and closes a fixed-shot window.
Add `--vsync off` to change only the window portion. Omit both `--window` and `--vsync` on
a headless runner. The interactive `run_window_check.py` also accepts `--vsync on|off`.

```powershell
python -B apps/viewer/tests/run_measurement.py --viewer $viewer --backend vulkan `
    --adapter $adapter --strict-validation --frames 300 --limits --window `
    --output build/measurement-check
```

### Profiler display comparison and report review

With profiling and window support enabled, `--measure-display hidden|compact|expanded`
runs the 1000 by 780 courtyard paused at time zero. Each process uses all-pass
recording, the same scene tools area and the same held sample (the 60th operation).
Leave the window untouched. The host records 120 warmup operations and 300 measured
operations, then drains outstanding results before writing the samples. Graph
retention, extra work observation and interactive diagnostics stay off.

Use an idle Windows desktop, an explicit adapter and a fresh output directory.
The comparison starts with five hidden pairs, then runs two balanced blocks.
Pass `--window-fps` and `--vsync` once to the script to set the same conditions for all
three layouts. Do not pair runs with different presentation modes.
The plan and each `display-measurement` header record the conditions. The script checks
each import against its producing color revision within the run, then compares scene
inputs, commands and submission coverage across runs. Inspect the raw
logs, `noise.json` and `comparison.json` together. The intervals describe these
blocks only.

```powershell
python -B apps/viewer/tests/run_display_comparison.py --viewer $viewer --backend vulkan `
    --adapter $adapter --output build/display-vulkan
```

To review a real headless report, build `origo-viewer` with
`ORIGO_BUILD_VIEWER_WINDOW=OFF` in a separate tree. Build `origo-measurement-review`
in the window tree with testing enabled. The script validates a complete courtyard
report with work, reverses its members and drives all 15 rank buttons in a test
ImGui context. This test projects just the fields the shared review panel needs.

```powershell
python -B apps/viewer/tests/run_report_review.py --headless $headlessViewer `
    --review $review --backend vulkan --adapter $adapter --output build/review-vulkan
```
