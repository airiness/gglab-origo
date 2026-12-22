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
[RHI swapchain checks](../../src/rhi/tests/README.md#swapchain-checks) for native parameters and
retirement, separate from pacing runs.

Separately run the [Hub profiler handoff](../hub/README.md#verification) with `--cross-backend`
and the [continuous measurement check](#measure-a-window) with
`--strict-validation --frames 300 --limits` **without** `--window`. Keep the handoff receipts,
reports and native logs; offscreen results have no window pacing or presentation mode.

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
runs. Use the recipes below for Viewer checks and [device acceptance](#device-acceptance).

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

### Courtyard image baseline

Capture the fixed 960 × 720 courtyard views from both an actual Win32 client and the offscreen
composite. `overview` uses the front oblique camera at 0 seconds. `reverse` uses a higher view
from the other side at 2 seconds. `reverse-edited` keeps that camera and time and moves only the
amber block off its plinth. The window shot has no overlay, camera input, or live animation.
The native capture checks submission, delivery, counts and array sizes. Use the Python
capture runner for an independent comparison of each triangle, material and vertex position.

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

### Offscreen CPU profiling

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
For archived `sandbox-window` reports (v2 or v3), use the same `--report` command;
no Sandbox installation is needed. A verified report prints its member count, stop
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

### Interactive profiler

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

#### From a pass time to its commands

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

#### Measure a window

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
