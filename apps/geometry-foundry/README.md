# Geometry Foundry

## Visual Studio

Run `.\open-vs.bat foundry` at the repository root. Press **F5** to start
[Geometry Storm](#geometry-storm). Choose **Work Under Pressure** in its emitter panel
to open the [interactive Two Cubes experiment](#work-under-pressure), or choose
[Beyond the Frustum](#beyond-the-frustum) to investigate culling. Choose
[Constant Effective Work](#constant-effective-work) in the investigation panel
to follow a moving object through culling, removal and slot reuse.
The filter also includes `origo-foundry-replay`,
`origo-foundry-offscreen` and **Tests/Geometry Foundry**. Build those targets
separately as needed. The window does not build the replay tools or tests.

For [Two Cubes under pressure](#two-cubes-under-pressure), use the Foundry workspace.
It enables Capture and Capture IO. Build the reader separately from the command line.
For example, after generating the VS 2026 workspace, run the following in PowerShell.

```powershell
$b = "build/windows-vs2026-x64-foundry"
cmake --build $b --config Release --target origo-foundry-offscreen origo-capture-reader
```

Use the paths and adapter selection in [Windows offscreen replay](#windows-offscreen-replay).
The default **All** workspace includes the window, CPU replay and plain offscreen
replay. Its Hub can launch Geometry Storm in process.

## CPU replay

The console program records emitter commands or replays a fixed number of ticks. Its only Origo
libraries are the application-local simulation and [procedural geometry](../../src/geometry/README.md).
The simulation uses Math and Core. The host supplies advancement requests and
owns any sampling schedule. No window, device, shader compiler or live service is needed.

### Build and verify

From the repository root in PowerShell with VS 2026, use a fresh build directory.
For VS 2022 substitute `Visual Studio 17 2022`.

```powershell
$b = "build/foundry-cpu"
cmake -S . -B $b -G "Visual Studio 18 2026" -A x64 -DBUILD_TESTING=ON `
    -DORIGO_ENABLE_VULKAN=OFF -DORIGO_ENABLE_D3D12=OFF -DORIGO_BUILD_VIEWER=OFF `
    -DORIGO_BUILD_FOUNDRY=ON
cmake --build $b --config Release --target origo-foundry-replay origo-foundry-tests origo-geometry-tests
ctest --test-dir $b -C Release --output-on-failure --no-tests=error -R '^origo-(foundry|geometry)'
$exe = "$b/Release/origo-foundry-replay.exe"
$recipes = "apps/geometry-foundry/recipes"
& $exe "$recipes/one-tick-lifetime.txt"
& $exe "$recipes/last-slot.txt"
& $exe "$recipes/rain.txt" "$b/rain-first.txt"
& $exe "$recipes/rain.txt" "$b/rain-next.txt" "$b/rain-first.txt"
```

Use a new output path per run. The optional second argument writes the canonical
inputs, geometry summaries, initial checkpoint and every completed tick. A third
argument compares the finished trace against a prior file, exactly, in order.
The reader accepts LF and CRLF. All three files are read in binary mode so a
Windows SUB byte (0x1A) cannot conceal trailing events or trace records.
Exit 1 reports a failure, including the first differing lines or a missing record.
The input file alone drives replay. Disabling trace output skips checkpoint sorting
and I/O. Compare traces on the same build and floating-point environment.

- **One Tick Lifetime** has one birth at 121 and contact at 122. Sampling odd ticks
  from 119 to 124 sees it once. Even ticks miss it.
- **Last Slot** replaces one falling cube with 1,024 cubes at tick 122. The final
  6,144 sections are logical demand. No instance or upload has been requested.
- **Rain** exercises 1,000 continuous candidates in 60 ticks, clearance, rejection,
  a stop and a final burst. It ends with 769 births, 768 deaths and 232 rejections.

Core checks these paths against a slow ID-ordered model, reverses dense storage,
changes host cadence and verifies a corrupted trace. The replay file test runs the
CLI with both line endings and checks extra records on both sides. Extended adds longer
mixed-emitter runs. Run the program with `BUILD_TESTING=OFF` by building only
`origo-foundry-replay` in a separate configuration.

### Record a run

Run `& $exe --record "$b/storm.txt" "$b/live.txt"` and enter one command per line.
The first line sets tick frequency, live capacity, seed and candidate budget.
Choose when to stop as you go. This example previews a burst, changes it, queues
it during a pause and lets the rain die out.

```text
start 60 64 17 100
queue 1 configure mixed 1 5 0.5 0.25 9.81 0 2 0 0 1 0 1 1 3
queue 1 rate 1000
advance 3
pause
preview 1 burst 10
cancel
preview 1 burst 2
commit
step
queue 1 rate 0
resume
advance 5
stop
```

- `queue` takes the emitter and action fields below. `preview` replaces a draft.
  `cancel` drops the draft and `commit` queues it. Only queueing assigns the next
  open tick and a serial. Neither preview nor cancellation touches candidate keys.
- `advance N` requests N ticks while running. During a pause it consumes nothing.
  `step` runs one tick and preserves the pause state. Waiting between commands
  creates no demand. A real-time host would schedule steps outside the simulation.
- `stop` ends input and saves the complete prefix from empty tick zero through the
  last completed tick, including ticks after the last command took effect.
  Finish at least one step and resolve all drafts and queued events before stopping.
  Invalid commands, premature EOF and budget errors terminate the session with
  exit 1. Discard partial files after any failure. Use fresh paths.

The optional second output streams live checkpoints, starting at tick zero.
Replay the saved recipe and compare every checkpoint in PowerShell.

```powershell
& $exe "$b/storm.txt" "$b/replayed.txt"
if ($LASTEXITCODE) { throw "Replay failed" }
$actual = Get-Content "$b/replayed.txt" | Where-Object { $_.StartsWith("tick ") }
if (Compare-Object (Get-Content "$b/live.txt") $actual -SyncWindow 0 -CaseSensitive) {
    throw "Live checkpoints differ from replay"
}
```

Keep the whole recipe. A later snapshot omits earlier rate credit, deaths and
rejections. Removing events and rewriting the count can produce another valid
recipe. Use the original input and independent checkpoints to verify identity.
The recorder keeps all committed events in memory and copies them at stop.

### Recording format

`Recording::Record` accepts resolved semantic events. `Save` and `Load` use
whitespace-separated fields. The header fixes the simulation, random algorithm,
shape table, units and priority rules for a run starting empty at tick zero.

```text
foundry-cpu-1 tickHz liveCapacity seed maxCandidatesPerTick endTick eventCount
tick serial emitter configure shape randomMaterial lifetimeTicks size radius gravity x y z vx vy vz spread speedSpread spin
tick serial emitter burst count
tick serial emitter rate candidatesPerSecond
tick serial emitter clear
```

Ticks start at one and cannot decrease. Positive serials increase across the whole
recording. The configure serial identifies the payload for future births. The
default is a stationary launch at (0,1,0) of a 0.5 m cube with radius 0.25 m,
gravity 9.81 m/s², fixed material zero, no age limit, scatter or spin.
Lengths are metres. Velocity is in m/s. Gravity is a nonnegative downward
acceleration. Zero lifetime disables age expiry. The size scales a unit mesh
independently of the contact radius.

Shapes are `plane`, `cube`, `sphere`, `cylinder`, `torus`, or `mixed` (equal weights
over the last four primitives). Curved meshes use 32×16, 32 and 48×20 subdivisions
respectively, with torus radii 0.375 and 0.125. Material flag 1 samples uniformly
from four logical slots. SplitMix64 mixing folds the seed, emitter, emission,
ordinal and channel/sample counter in order. The top 53 bits select a value
in [0,1). Independent position and velocity components use symmetric uniform
offsets with the given half widths. Initial yaw is uniform around +Y. A signed
uniform angular velocity bounded by spin (rad/s) rotates around world +X before
applying the result to the yawed object.

A burst snapshots its payload at the event. Continuous emission follows bursts
using the final settings for that tick. Positive rate changes carry the remainder.
Rate zero stops emission and discards the remainder. Clear removes only prior
survivors of the named emitter, preserving counters and new requests. Clear takes
priority over descending contact, then age expiry. Contact requires strictly
negative vertical velocity and a centre at or below the radius at the completed
tick. The decision uses integer age and tick frequency. Ambiguous signs are
resolved from the launch data without a tolerance on height or velocity.
Pause consumes no events.
A single step consumes the next tick and preserves pause.

Batch numbers start at one per emitter for nonempty batches. Admission follows
emitter, batch and zero-based ordinal. Capacity rejection consumes the candidate
key. Accepted objects receive increasing 64-bit IDs local to the run. Dense
indices can change on removal. The tick and per-tick candidate limits are each
at most 2³²−1, bounding all cumulative counts. Exceeding the declared candidate
budget fails the step before mutation. Traces grow with the sum of live counts
and events, so reserve full tracing for bounded runs.

## Windows offscreen replay

The optional console host uses the same recordings and fixed steps. It requires Render,
RenderGraph, one graphics backend, an offline shader compiler and the App entry component.
The host owns the device, submissions and graphics queue waits. It has no window, UI,
Viewer or presentation dependency. Capture adds the graph bridge, execution snapshots
and Detailed Work inspection. Neither host configuration requires profiling.

Run the following in a PowerShell session with the VS 2026 x64 toolchain. Use a fresh
build directory per backend and configuration. Use the same backend in both commands
below. Set the adapter to your Vulkan device UUID or Windows `luid:<16 hex digits>`.

```powershell
& {
    $ErrorActionPreference = "Stop"
    $api = "vulkan" # or d3d12
    $capture = $true
    $b = "build/foundry-$api"
    $components = if ($capture) { "app_entry;graph_capture" } else { "app_entry" }
    $targets = @("origo-foundry-offscreen", "origo-foundry-submission-tests",
                 "origo-foundry-replay", "origo-foundry-tests", "origo-geometry-tests")
    if ($capture) {
        $targets += "origo-capture-reader"
        if ($api -eq "vulkan") { $targets += "origo-foundry-mesh-record" }
    }
    cmake -S . -B $b -G "Visual Studio 18 2026" -A x64 -DBUILD_TESTING=ON `
        "-DORIGO_ENABLE_VULKAN=$($api -eq 'vulkan')" "-DORIGO_ENABLE_D3D12=$($api -eq 'd3d12')" `
        -DORIGO_DEPLOY_D3D12_DEBUG_LAYER=ON -DORIGO_BUILD_FOUNDRY=ON -DORIGO_BUILD_VIEWER=OFF `
        -DORIGO_BUILD_RENDER=ON -DORIGO_BUILD_RENDERGRAPH=ON -DORIGO_BUILD_SHADERC=ON `
        "-DORIGO_APP_COMPONENTS=$components" "-DORIGO_BUILD_CAPTURE=$capture" "-DORIGO_BUILD_CAPTURE_IO=$capture"
    if ($LASTEXITCODE) { throw "Configure failed" }
    cmake --build $b --config Release --target @targets
    if ($LASTEXITCODE) { throw "Build failed" }
    ctest --test-dir $b -C Release --output-on-failure --no-tests=error -R '^origo-(geometry|foundry)'
    if ($LASTEXITCODE) { throw "Regression failed" }
}
```

Use the entire `apps/geometry-foundry/bin/Release` directory from that build, including
`SceneShaders` and the local Agility SDK for D3D12. Each launch checks the deployed
programs against the compiled SHA-256 manifest and the selected device profile.
For a build without Capture, set `$capture = $false` in a fresh build directory
and use `plain`. This omits both `origo-capture-reader` and
`origo-foundry-mesh-record`. Both variants deploy
the six raster, seven Work and five Mesh programs and check the producer digests.
Plain Direct loads only the six raster programs. Both builds can use a compatible
`ORIGO_SHADERC_EXECUTABLE` instead of building shaderc.
Use Khronos synchronization validation or the deployed D3D12 Debug Layer for
[device acceptance](../../TESTING.md#acceptance). Preserve both native streams.

```powershell
$api = "vulkan"
$adapter = "<device UUID>"
$b = "build/foundry-$api"
$app = "apps/geometry-foundry"
$exe = "$b/$app/bin/Release/origo-foundry-offscreen.exe"
$reader = "$b/capture-reader.pyz"
$out = "$b/run-$(Get-Date -Format yyyyMMdd-HHmmss-fff)"
foreach ($case in "bindings","odd","even","slot","mapping","expanded") {
    $recipe = if ($case -in "slot","mapping","expanded") { "last-slot" } else { "one-tick-lifetime" }
    & $exe $api $adapter $case "$app/recipes/$recipe.txt" "$out/$case" capture
    if ($LASTEXITCODE) { throw "Replay failed for $case" }
    python -I -B -S "$app/tools/check_offscreen.py" "$out/$case" $case capture $reader
    if ($LASTEXITCODE) { throw "Incomplete or invalid evidence for $case" }
}
python -I -B -S "$app/tests/check_damage.py" $reader "$out/bindings" "$out/slot" `
    "$out/odd" "$out/mapping" "$out/expanded" "$out/controls"
if ($LASTEXITCODE) { throw "Damaged evidence was misclassified" }
```

Use a new destination on every launch. Replace `capture` with `plain` in both commands
to disable execution observation, Work and snapshots. The plain checker needs no
reader. Use `limited` with `bindings` for one outstanding Work group. A refusal
leaves the view and draw statistics intact. Add `--no-output` to both commands to
omit the final composite and readback while retaining the same scene plan.

| Plan | Expected handoff |
|---|---|
| odd, even | Draw a shared warm-up cube (host ID 0), publish its removal and drain. Sample 119/121/123 or 120/122/124. Only odd creates and removes Q, uploading 304 and 112 table bytes. Output uses the middle sample. |
| slot | Warm the tables. Complete A at 121. At 122 the last creation hits the instance limit. Publish 1,023 replacements without a view, drain, then add only the missing one. Hold the fallback color and A until the view encounters color pressure. Release the fallback on retry. Output still uses A after slot 0 changes generation. |
| mapping, expanded | Raise instance capacity to 1,025. With 6,144 mappings recover from mapping exhaustion. With 6,150 mappings replace the whole batch at once. Output uses the final view. |
| bindings | Pause at 121. Rebind Q from the unit cube to the smaller cube, keeping both materials alive. Repeat the view unchanged. Set the default explicitly, clear it, then set green on the visible −X face. Mapping uploads are 0, 0 and 32 bytes. |

### Reading a run

Copy the entire run after the host exits. Supply the checker, reference recipes and
trusted reader separately. `recipe.txt` and the named plan replay the simulation and
submission schedule. `replay.json` records the actual run, scene, capacity, lifetime,
attempts, edits, successful publications, deliveries and completions. IDs are scoped
to that run. Use integer-preserving JSON. Object references are scene, slot and
generation. Each publication covers the accepted edit prefix ending at `throughEdit`.
Apply new edits in order. A binding remains valid until the publication replacing
or removing it. The two immutable geometry records retain the exact inputs accepted
by CreateGeometry, including the local box. Resolve them through the original
published section. FP32 values use unsigned bit patterns and column-major matrices.

Each target allows four attempts. A refusal can precede recording or carry a
graph and a queue attempt ID without a business point. Only an observed attempt
has execution evidence. A pending cancellation needs a completed recovery before
retry. Read `drained` in order using the attempt count, published sequence,
completion point and edit prefix. A released color belongs to a particular
publication and producer point. Content revisions can coincide across leases.

`view-N` is a Capture snapshot for scene sequence N. Larger compact lists continue
at `view-N-1024`, etc. Keep the original positions. A pure publish has no view.
`early` freezes the first pending observation. The final snapshot can include
later results and output while preserving the original inputs and publication.
The producer confirms one selected section per occupied view,
including its transform and mapping. Work supplies the actual projection and
selected consumption. No physical addresses or full command capture are claimed.
`color.rgba` is 64 × 64 tightly packed opaque RGBA8. The checker ray-tests the
single-cube frames and checks the empty frame. For the burst it tests an 8 × 8
grid of rays against the accepted transforms, skips uncertain edges and checks
complete Work membership when observed. It returns 0 for the requested coverage,
3 for identified input gaps and 1 for contradictions or failed reads. The damage
test mutates fresh copies, including rehashed execution payloads.

Review failures in the native logs and any `partial.json`. Output GPU status
and file delivery are separate. Closing collects outstanding results even when
recording or saving the image fails. A scene error may
require cancellation settlement before retry. A terminal fault stops the run.
An unresolved ownership deadline stops the process without unwinding borrowed
GPU resources. Neither a missing output nor unavailable Work reverses a publication.

### Two Cubes under pressure

Reuse the offscreen build, adapter, executable, reader and fresh output root above.
The one-tick recording freezes two half-metre cubes. Both bind the unit cube and
only B overrides section 1 with green. The view draws all twelve sections directly.
The capacity argument limits a separate compute list, with frustum culling off.

```powershell
$recipe = "$app/recipes/two-cubes.txt"
$check = "$app/tools/check_pressure.py"
foreach ($c in 0,1,5,6,7,8,11,12) {
    & $exe $api $adapter two-cubes $recipe "$out/c$c" capture $c
    if ($LASTEXITCODE) { throw "Replay failed for C=$c" }
    python -I -B -S $check "$out/c$c" capture $c --reader $reader
    if ($LASTEXITCODE) { throw "Inspection failed for C=$c" }
}
& $exe $api $adapter two-cubes $recipe "$out/stats" statistics 8
python -I -B -S $check "$out/stats" statistics 8
& $exe $api $adapter two-cubes $recipe "$out/direct" plain
python -I -B -S $check "$out/direct" plain
```

Supply the expected mode and capacity independently of the run. Detailed
(`capture`) keeps the fixed map, original list and position-matched checks in
`replay.json`. Keep the entire output directory. The reader also checks the
execution snapshots with the separately supplied reader. It traces B1 through
its published instance, geometry, map slot, override, first triangle and vertex.
A missing B1 outside the prefix is legal. World coordinates use an absolute
tolerance of 0.00001 m per component. Keys, indices, source positions and
input matrices use exact values. The fixed layout is checked for consistency
with the fresh pool and B1 input proof. This cannot establish internal
allocation order or unseen reservations.

Use `geometryVersion` to compare the validated unit mesh across fresh Runs.
It is the SHA-256 of compact JSON containing the original FP32 position
words, indices, bounds and section ranges with default material slot and
generation. Keep scene identity separate. The two bindings start at
publication 1 and remain immutable through the last view. The report shows
the selected B1 binding, map slot, list index and consumer check per available
Detailed view. A null index means the prefix ended before B1. A refused
observation carries no item or count verdict.

With eight entries, either cube may take the first six slots. The other must
contribute sections 0 and 1 in order. Expect 12 requested, 8 effective, 4
dropped and overflow. At zero capacity the fixed reference and demand remain.
Capacities above the twelve material mappings fail before submission.
Statistics returns counts only. Plain omits Work. Direct pixels check the
raster path independently of compute consumption.

For paired views, append a byte budget to `capture C` and pass the same value
as `--budget` to the checker. Both views submit before polling. The second
provides the image, then a third exercises recovery after draining. The host
predicts whether both observations fit before submitting. With two groups
and 1,824 bytes, two 912-byte reads at C=6 fit. At C=12 each needs
1,584 bytes, so expect the second readback to be refused. Repeat with 3,168
bytes to admit both. The checker exits 3 for the expected observation gap,
0 for complete requested coverage and 1 for invalid or missing evidence.

The reader accounts for every recorded compute and copy pass, including
first-view table and geometry initialization. Each copy must follow the
last writer of its resource. Append produces the list and raw counts,
Finalize writes the bucket and Consume writes checks and updates diagnostics.
Without consumption, Append is the final diagnostics writer. Independent
passes can move. An unknown pass or extra dispatch invalidates the evidence,
including when the budget precludes Work copies. At zero capacity the
replay still requires two empty arrays for the list and checks. The snapshot
carries an absent item payload. IDs, counts and flags retain their JSON types.

The CPU prefix, consumer and pass-order controls also run with
`python -I -B -S "$app/tests/pressure_cases.py"` without a device.

### Direct drawing and compact Work references

Use the Develop or Release offscreen build with Capture, the deployed programs,
the trusted reader and an explicit adapter from [offscreen replay](#windows-offscreen-replay).
Keep a separate fresh output directory for each backend. With the same PowerShell
variables, run the following once per backend under its validation layer.

```powershell
$test = "$app/tests/draw_reference.py"
$inputs = "$out/inputs"
python -I -B -S $test prepare $inputs
if ($LASTEXITCODE) { throw "Input preparation failed" }
foreach ($run in (Get-Content "$inputs/runs.json" -Raw | ConvertFrom-Json)) {
    $options = $run.options
    & $exe $api $adapter $run.plan "$inputs/$($run.recipe)" "$out/$($run.name)" @options
    if ($LASTEXITCODE) { throw "Failed $($run.name)" }
}
python -I -B -S $test check $out --reader $reader
if ($LASTEXITCODE) { throw "Reference check failed" }
```

Keep the native streams, deployed binaries, inputs and entire result directories.
The last command works offline after relocation. It reconstructs the expected
recordings independently of `runs.json`. Each row starts a new process. Identify
a publication by Run, scene, sequence, revision and completion point together.
Recovery at capacity 12 is a fresh replay of the same input.

The `outside` plan enables Work frustum culling. At the end of tick 1 (120 Hz,
seed 0), A and B share the unit mesh, scaled to 0.5 m. Each centre is at
y = 0.26 m and z = 0. Keep both bindings and change only the x coordinates.
Read probes at y = 32 in the 64 by 64 direct image, with origin at top left.

| Recording | A and B x (m) | Passing objects | x = 22 (A1) | x = 40 (B5) | x = 45 (B1) |
|---|---|---|---|---|---|
| left | −0.625, 8 | A | red | blue | blue |
| right | 7, 0.625 | B | blue | red | green |
| empty | 7, 8 | none | blue | blue | blue |
| both | −0.625, 0.625 | A and B | red | red | green |

Direct raster submits all 12 sections in every row. The separate Work path
reserves a contiguous block per passing object. Check the fixed map at the
original addresses, the compact list in reservation order and the actual
consumer result at each retained index. The report lists the four words per
item (instance slot, section, instance generation, geometry generation).
The empty view dispatches Consume with no valid items. At zero storage with
both objects visible, all 12 are dropped and Consume is omitted. Plain runs
omit the Work request entirely and must reproduce the full direct image.

For both objects, capacities 12, 6, 8, 0 and 12 retain 12, 6, 8, 0 and 12
items. When truncated, check the actual prefix, including either legal order
at 6 + 2. A probe's `retained` flag describes its front section only. At
capacity 8 with A first, B1 survives and B5 does not, yet both are visible
in the direct image. A future list-driven raster test must resolve coverage
from the surviving triangles before comparing a truncated image. These runs
do not issue indirect draws.

The offline controls pair real checks with each legal block order, then
reject an early switch, an unmatched reorder, stale A evidence and incorrect
publication, binding or material identities. Synthetic orders exercise the
reader only. Keep the shorter CPU cases in `origo-foundry-pressure` for
routine regression and use this matrix when changing consumption or drawing.

### CPU visibility reference

Run from the repository root with Python 3.8 or later. The first command
also runs as `origo-foundry-visibility` in a top-level Foundry test build
when Python is available. Both graphics backends can be disabled.

```powershell
$test = "apps/geometry-foundry/tests/visibility_cases.py"
python -I -B -S $test
python -I -B -S $test --runs $out
python -I -B -S $test --right-cut $image
```

`--runs` accepts one backend's eight Detailed directories from the direct
drawing recipe above. It reads the original recipe, publication and direct
image in each directory. It checks the first publication's FP32 transforms,
bindings, fixed slots, compact prefix and same-index compute results.
Use the original drawing check separately for the snapshots and plain runs.

The CPU reference tests rays through all 64 × 64 pixel centers against
the indexed triangles. Direct uses every enabled section. A capacity
experiment uses only sections in its independently specified reservation
prefix. A separate screen-space rasterizer produces simulated visibility
bytes. The checks follow each code through the group, item, section and
standard triangle, including reordered groups and same-color face changes.
The two-cube case uses first-generation bindings, no near-plane crossings
and a fixed unlit palette. Grid and storage checks model a 16-triangle group,
32,768 groups per row and 64-thread linear dispatches. Check the instance
scan separately from list and group-table clears. With only the last slot
active and a one-group X limit, 64 slots fit and 65 fail even when each
clear covers just one entry. A zero-capacity list still requires the scan
to count demand. These are CPU limit checks for the uninstrumented model.

`--right-cut` checks a tightly packed, top-left, linear RGBA8 image of the
`right` recipe with culling on and capacity 2. Use the resolved scene before
any optional color processing. The mask excludes centers less than 1/16
pixel from any projected edge of B. Of 4,073 stable pixels, 31 change color
and 29 switch faces without changing color. Passing the full Direct image
must exit 1 with the final diagnostic
`ValueError: pixel 40,32 expected 0000ffff got ff0000ff`. Require exit 0
on the correct limited image. The image alone cannot prove the identity at (38,32).
The `left` control has identical full and limited colors.

The JSON separates simulated results, optional Direct inputs and expected
rejections. These CPU checks do not submit draws, test a device's UNORM
conversion or qualify an indirect rendering path.

### Offline Mesh consumption fixtures

Run `origo-foundry-mesh-consumption` with the CPU build above or use the first
command below. It needs no archives. For the other two commands, set `$out`
to one backend's eight Detailed Direct directories and `$fixtures` to a fresh
directory. Omit `--runs $out` in both commands for fully synthetic inputs.

```powershell
$test = "apps/geometry-foundry/tests/mesh_consumption_cases.py"
python -I -B -S $test
python -I -B -S $test --runs $out --write $fixtures
python -I -B -S $test --runs $out --read $fixtures
```

`--write` creates and rereads a test fixture per case. After relocation,
`--read` checks the supplied files without generating work or rasterizing.
Require exit 0. Missing or inconsistent evidence exits 1. The simulation
also runs rejection and recovery controls on copies. Reports separate the
supplied `direct` inputs from `simulated` results in both modes. With
`--runs`, supply `--origin` to identify original or derived inputs. Reports
include that declaration (default `unspecified`) and the exact recipe, replay
and image hashes. Neither the declaration nor the hashes authenticate a run.

With `--runs`, the Direct reader above checks the frozen scene, original
image, Work list and same-index compute checks. The simulation expands that
exact prefix. Replacing it with another legal reservation fails this replay.
When checking an independent reservation, omit the Direct pairing and use
the supplied item's original index. Both 6 + 2 orders are legal. Group
order may change again. The reader validates coverage per item before
decoding each hit and comparing all 4,096 simulated pixel centers with rays.
It checks both cubes through full, half, cut, zero and restored capacity,
an empty world, all culled and the right-only 12 → 2 → 12 experiment.

Each `foundry-mesh-fixture-1` directory contains the following test data.

| File | Interpretation |
|---|---|
| `record.json` | Case, optional Direct provenance, simulated receipt, per-pass input versions and indirect source. Versions such as `right/items` name the current case and resource. |
| `bucket.bin`, `items.bin` | Four little-endian uint32 words per bucket or item. Items cover the logical capacity including cleared tails. |
| `groups.bin`, `header.bin` | Four words per group (item index, first triangle offset, count, zero) and four per header (group count, error flags, sequence low and high). |
| `arguments.bin` | One separate 12-byte little-endian XYZ record from the simulated GPU finalizer at offset zero. All culled still records (0,1,1). No candidates or zero capacity leaves groups, header and arguments empty. |
| `visibility.rgba`, `color.rgba` | Top-left 64 × 64 RGBA8. Visibility stores the low byte first, seven local bits and all ones for background. Color is linear, unlit and opaque. |

The command source check rejects old versions, bucket or header aliases,
CPU counts and readback even with identical XYZ bytes. A nonzero error
flag fails even when the command correctly suppresses all groups. These
versions and serials belong to a test fixture. Actual GPU bindings, barriers,
device conversion, coverage and same-session recovery still need separate evidence.

### Offscreen Mesh replay

The default path is Direct. For the one-tick `outside` and `empty` plans,
append `--mesh [C]` after `plain`, `statistics` or `capture`. This selects
one unlit bucket, frustum culling, Mesh visibility and base-color resolve.
Omit C for complete rendering. An explicit experiment accepts 0 through 12.
The capacity and culling policy also apply to any Work observation.
Mesh always loads the three compact Work programs and all five Mesh
programs. Only `capture` needs the four Detailed programs on this path.
An ambiguous adapter, missing capability, disabled Mesh or wrong program
fails the run. Keep the native logs and deployed files with the results.

With Capture, the scripted RHI and SPIR-V enabled, build
`origo-foundry-mesh-record` and run `origo-foundry-mesh-replay` through
CTest. It uses the deployed containers, plan parser, SceneSession, offscreen
output, archive and readers. A test device records commands and supplies
scripted Work and pixel bytes. This test executes no shaders. To keep the
inputs and outputs, use a fresh directory and the Release build above.

```powershell
$check = "$app/tests/mesh_replay.py"
$scripted = "$b/scripted-$(Get-Date -Format yyyyMMdd-HHmmss-fff)"
python -I -B -S "$app/tests/mesh_replay_cases.py" "$b/Release/origo-foundry-mesh-record.exe" `
    "$b/$app/bin/Release/SceneShaders" $reader $scripted
if ($LASTEXITCODE) { throw "Scripted replay failed" }
```

For a device run, first qualify the selected adapter, Mesh limits, indirect
draw and zero-group behavior, shader bindings and RGBA8 byte round trip.
Use a fresh output directory, explicit backend and device selector as above.

```powershell
$check = "$app/tests/mesh_replay.py"
$runs = "$b/mesh-$(Get-Date -Format yyyyMMdd-HHmmss-fff)"
python -I -B -S $check prepare $runs
if ($LASTEXITCODE) { throw "Cannot prepare recipes" }
foreach ($row in (Get-Content "$runs/runs.json" -Raw | ConvertFrom-Json)) {
    $options = $row.options
    & $exe $api $adapter $row.plan "$runs/$($row.recipe)" "$runs/$($row.name)" @options
    if ($LASTEXITCODE) { throw "Failed $($row.name)" }
}
python -I -B -S $check check $runs $reader --origin "$api $adapter" --work-copy "$runs/decoded"
if ($LASTEXITCODE) { throw "Mesh evidence rejected" }
```

Each row starts a new process. Full, cut and restored runs test replay across
fresh sessions. The `right` recipe fixes a single passing instance, so even
with observation off its C=2 image must turn (40,32) blue while (45,32)
stays green. The two-instance C=8 case uses that publication's validated
original prefix. The reader checks stable pixel centers against independent
rays, all pixels on clears, and exact image equality between matched runs.

Direct retains its unversioned compute/copy projection. Mesh adds a
`mesh.schemaVersion` of 1 for the request and a separate Mesh receipt per
publication. Observed Mesh uses `execution.schemaVersion` 2 with typed
`dispatch`, `mesh-indirect` and `draw` commands. Its origin binds the Run,
operation, graph, submission, scene, sequence and revision. Unknown versions fail.

The Foundry replay's `execution.meshResources` comes from the graph resource
table, final contents and planned reads. The reader locates the slots by name
in table order and checks both commands against that graph. The finalizer
writes a 12-byte indirect record and a separate 16-byte shader-readable header.
The raster pass reads the former as an indirect argument. Both raster and
resolve read the header. Resource numbers may differ between plans.

`argumentEvidence` reports `graph-checked` even when culling leaves zero
**expected** groups and the host records one draw. A static empty scene or
C=0 has neither buffer and records no visibility or resolve draw
(`no-draw-checked`). Plain runs report `unobserved`. These checks establish
consistency within the recording. They do not authenticate a rewritten archive
or report GPU-written argument words. Direct counts exclude both Mesh draws
and fullscreen resolve.

For an older set of Mesh execution v1 replays, add `--legacy-projection` to
the `check` command. Its observed rows report `projection-only`. They cannot
distinguish two commands that agree on the wrong buffer. The default check
requires v2 on every observed Mesh row. Neither mode changes the public
Capture package or the Direct reader.

The optional `--work-copy` directory contains `source.json` with input hashes
and publication identities, plus little-endian `bucket.bin` from decoded Mesh
statistics and `items.bin` from the Detailed list including its cleared tail.
Plain emits neither. These derived copies carry no binding proof. The host
stores the composed output in `color.rgba`. It does not read back the original
scene tables, groups, header, indirect words, raw visibility or pre-composite
color. Actual group counts and same-color surface identities remain unknown.

#### Read a relocated Mesh replay

Keep the complete run directory, including `runs.json`, its recipes, snapshots,
outputs and `decoded/`. On the trusted originals, freeze the digest of each
file set outside it. The optional Render set includes exactly one adjacent
`<directory>.validation.log` or legacy `<directory>.log`. Move that log with
the directory and keep their names. Write reports outside both inputs.

```powershell
$read = "$app/tests/mesh_reader.py"
$foundryPin = python -I -B -S $read digest $runs
if ($LASTEXITCODE) { throw "Missing Foundry archive" }
$renderPin = python -I -B -S $read digest $renderRuns --render
if ($LASTEXITCODE) { throw "Missing Render archive or log" }
```

After transfer use the saved pins, never a digest generated from the copy
under investigation. Supply a trusted Capture reader separately. The first
command below works without Render. The second also takes a trusted directory
containing the matching Render readers `mesh_evidence.py`, `mesh_audit.py`,
`check_visibility.py` and `visibility_identity.py`. These are executable
inputs. Verify their provenance independently of the data.

```powershell
python -I -B -S $read check $runs $reader --digest $foundryPin
if ($LASTEXITCODE) { throw "Foundry replay rejected" }
python -I -B -S $read check $runs $reader --digest $foundryPin `
    --render $renderRuns --render-digest $renderPin --render-support $support
if ($LASTEXITCODE) { throw "Mesh comparison rejected" }
```

The reader reopens every publication and snapshot, checks the recipe and
Run order and reconstructs the decoded files byte for byte. Add
`--legacy-projection` only for the older execution format. The JSON report
keeps the declared origin, per-Run evidence and file hashes. For scripted
readbacks the reader reconstructs each expected buffer from the checked
publication. It compares the fixed table, list, counts, bucket, diagnostics
and consumer records in allocation order, plus the final color. Each 96-byte
consumer must match its list position, including zero padding and the cleared
tail. Zero capacity omits the list and consumers. Statistics omits all three
Detailed buffers. Plain supplies only color. This tests recording and decoding
without executing shaders. A host origin string alone cannot attest device
execution.

Render data stays under `render`. Its own reader validates the sequence,
source tickets, bindings and raw observations. Each frame's `sources` and
`hashes` list physical captures. At zero capacity, `storage.bin` is a 16-byte
placeholder. The empty logical list appears under `derived["items.bin"]` with
its parent, range and digest. There is no separate list file for that frame.
Foundry checks the overlapping
two-cube cases against its independent Work and ray references. Logical object
and section order may differ across Runs. If legal truncations keep different
sections, each image is checked against its own prefix and zero pixels are
compared across Runs. A missing counterpart is explicit. Direct and plain
controls compare stable colors without claiming a common recorded camera or
any surface identity. Only the observed Render sweep supplies measured
same-color surface changes. Older Render sets lack a process key and that
sweep. None of these comparisons fills a missing Foundry capture or proves
that separate host processes shared a session.

#### Check a Foundry producer submission

Use this separate entry for the two-cube **Detailed** Mesh captures made with
a controlled observer. Ordinary replays have no producer tickets. Run the
preceding reader for those, including Direct, plain and Statistics controls.
The normal host does not request extra readbacks or deploy an observer.

Keep `<case>/mesh/submission.json` and the files it names alongside the
original `replay.json`, recipe, snapshots and final `color.rgba`. Supply a
trusted, separately frozen launch record `<case>.pin.json` with `case`, integer
`run`, `kind` and the `digest` of the whole case directory. Keep the launcher,
validation log, executable and shader identities with that record. Recomputing
a pin from an untrusted package cannot establish its origin. The reader never
launches the host. Use the trusted Capture reader and matching Render
`check_visibility.py` and `visibility_identity.py` from the source revision.

```powershell
python -I -B -S "$app/tests/mesh_submission.py" "$runs/full" "$runs/full.pin.json" $reader $support
if ($LASTEXITCODE) { throw "Producer submission rejected" }
python -I -B -S "$app/tests/mesh_submission_cases.py" $runs $reader $support
if ($LASTEXITCODE) { throw "Submission controls failed" }
```

The second command expects `full`, `cut`, `restore`, `culled`, `zero`,
`right-six` and `right-cut` from distinct launches. It changes temporary
copies, refreshes their hashes and checks rejection and recovery. At (38, 32)
the right-hand cube changes from triangle 11 to 0 while remaining red.

Schema 1 distinguishes a `scripted-plan` (ticket metadata only) from a
`foundry-device` record. The latter joins the graph and publication to copies
on the producer point, verifies the original Work order, dispatch arguments,
groups, scene tables and visibility against independent rays, then compares
the producer color with the later composite readback byte for byte.
The report keeps the original replay projection under `replay` and measured
records under `consumption`. A zero-capacity view has no argument record.
Its empty list is derived from the physical placeholder. An all-culled view
still has a measured (0, 1, 1) command. The data does not measure shader
invocations for groups with no visible pixels.

### Matching a D3D12 launch to the qualification run

Use a clean build with both backends for the scripted tests and
`render-mesh-consumption`. The scripted adapter needs SPIR-V. For hardware,
select D3D12 explicitly and use one approved adapter name and nonzero LUID.
Use the 16 hex digits for Render and the `luid:` prefix for both Foundry hosts.
Follow the [validation setup](../../src/rhi/tests/README.md#validation-evidence).
Run the qualification with the matching `mesh-inputs.txt` using
`src/render/tests/support/mesh_evidence.py run`, `--backend d3d12`, `--adapter`,
`--luid` and a fresh `--output`. Require the device and probe checkpoints,
including the (0, 1, 1) and (1, 1, 1) argument records and both complete
64 × 64 RGBA8 byte patterns, before starting Foundry. Check that the actual
Core path belongs to each executable's own deployment. Keep the requested
and loaded SDK versions, executable and DLL digests, generated program
digests and deployed bytes, adapter listing, commands, process IDs, native
streams, exit status and run files in a separately sealed launch record.

For each successful Foundry process, verify the Debug Layer stream with
`mesh_evidence.d3d_validation(stderr, complete=True)`. In a trusted offline
reader with this application's tests on its import path, call
`mesh_backend.check_host(stdout, adapter=..., luid=..., sdk=..., executable=...,
qualification=..., programs=..., **options)`. Supply the original absolute
executable path, complete verified Render qualification transcript and
independently pinned map of all 18 scene program stems to SHA-256 strings.
The reader joins the request header to the selected and created device by
name and LUID, checks both SDK versions and matches the scene program hashes.
The identity and limits must precede the device checkpoint and be unique
across the transcript. Verify each deployment root separately. The Render
qualifier and the Work host can load the same SDK from different directories.
The following options select
which native log fields to require.

| Host | Options | Evidence |
|---|---|---|
| Window or file pressure replay | `pressure_run` from the checked journal, `mesh` from the requested path | Run and device closure. Mesh also prints five program hashes, limits and 1024/16 enabled descriptors. Only file replay records output pixels. |
| Mesh Work replay | `detailed=False` for plain or Statistics | SM 6.6, binding strategy, Mesh limits and loaded program hashes. The host requests 512/8 and does not print the actual capacities. |
| Isolated Detailed Work observer | `observer=True` | Also require the observer's enabled 512/8 record. Check tickets separately with the submission reader. |

The qualifier uses 256/8. Its results cannot supply a missing host record.
The Work console log lacks a Run ID, so retain the external process-to-folder
association. Keep the observer's source difference and launch separate from
the normal host. Scripted log rejection and recovery run under
`origo-foundry-mesh-replay` without starting a device.

### Capacity and dispatch boundaries

The same console host supports the following independent one-tick inputs.
Choose the case and capacity before reading a result. Pass the case to the
reader with `--case` (`two-cubes` by default). Use a fresh output directory
for each invocation. Both the host and reader reject capacities above M.

| Case | Recording | M | Detailed expectation |
|---|---|---|---|
| `uneven` | two-cubes.txt | 12 | A has six sections. B binds the smaller cube with its last two faces in one section. R=11. At C=7 accept A0..5 B0 or B0..4 A0..1. At C=12 check all eleven items and the cleared tail. |
| `empty` | empty.txt | 12 | No instances. There is no section selection. |
| `disabled` | two-cubes.txt | 12 | Two instances with raster disabled. B1 still has published inputs. Both tested and passed are zero. |
| `outside` | outside.txt | 12 | Two enabled cubes wholly beyond the right plane. Only this case enables the existing Work culling option. Expect two tested, none passed and twelve direct draws. |
| `ten-cubes` | ten-cubes.txt | 66 | Ten shared six-section cubes, R=60. The eight additional cubes are offscreen with culling disabled. C=63, 64 and 65 each yield E=60. |

```powershell
foreach ($job in 'uneven 7','uneven 12','empty 8','disabled 8','outside 8',
                  'ten-cubes 63','ten-cubes 64','ten-cubes 65') {
    $case, $c = $job.Split(' ')
    $inputName = if ($case -in 'uneven','disabled') { 'two-cubes' } else { $case }
    $dir = "$out/$case-$c"
    & $exe $api $adapter $case "$app/recipes/$inputName.txt" $dir capture $c
    if ($LASTEXITCODE) { throw "Replay failed for $job" }
    python -I -B -S $check $dir capture $c --case $case --reader $reader
    if ($LASTEXITCODE) { throw "Inspection failed for $job" }
}
```

For additional cases the report includes both geometry versions and the
recorded `consumeGroups` for each observed publication. A present dispatch
uses 64 threads per group and covers C, so expect X=1, 1, 2 in the ten-cube
sweep. At C>0 the empty and disabled views clear the checks without a
consumer dispatch. The outside view dispatches the consumer with zero
effective items. All three still deliver counts and a cleared fixed map.
Detailed evidence keeps M fixed entries and C list and check entries.
Only the original first E entries belong in the capture payload. Verify
the zero suffix separately. Counts alone cannot certify consumption.

To exercise refusal, request `capture 67` for `ten-cubes` or `capture 13`
for `two-cubes`. Expect a nonzero exit before device selection and no
record directory. Repeat at 65 or 12 with a new destination. Each Run
stands alone. A larger result cannot supply missing items from a truncated
or unobserved view. The prefix does not identify unseen reservations.

## Work Under Pressure

Build [the window](#geometry-storm) and launch it directly, or open Geometry Storm
from Hub. **Work Under Pressure** finishes the current Storm session and starts a
fresh Run on the same window. Apply any queued emitter changes first. Use the
following commands from a writable directory for a recorded investigation. Choose
a fresh output path per launch and keep the normal 1024 × 640 client size.

```powershell
& $exe --backend vulkan --pressure --out "$b/cubes"
```

### Create

The start matches `recipes/two-cubes.txt`. Two stationary half-metre cubes share
one six-section mesh, without frustum culling. B overrides the second face with
green. Direct with lighting is the default. The fixed camera, two-slot pool, map capacity
M = 12 and palette belong to pressure plan version 1. The CPU world stays at
tick 1. Each successful view has its own publication, including idle repeats.

* **C** limits Work entries independently of the object count and M. Use **Apply**,
  Enter, the step buttons or a preset. Out-of-range edits are rejected before
  submission and the preceding C stays in effect. **Scan** publishes the eight
  displayed values in order. At C = 0, Detailed still tests both cubes and
  reports all 12 requests dropped.
* **B: merge last faces** switches B to a smaller cube with its last two faces
  combined. This changes geometry and section count together. C = 12 now has
  one unwritten tail entry. Uncheck to restore the original binding.
* **Pair, drain, repeat** defers Poll between two Detailed views, collects the
  results, then requests another view. The estimate covers logical Work copies
  only. Two 912 B observations at C = 6 fit the default 1,824 B. Two 1,584 B
  observations at C = 12 require `--work-budget 3168`. If the second readback
  is refused, the scene and Work still execute. A later result covers only its
  own publication.

### Investigate

**GPU Work** shows a publication number, revision, producer point and delivery
age in views (delivery number minus producer number). It starts on the latest
view. Use the drop-down to pin an earlier sample including a budget gap, then
**Live** to return. This panel keeps up to 64 samples, coalescing idle repeats.
The journal keeps each publication. The main scene stays live while pinned.

Select a **Work Projection** tile to follow a section. The rows use the fixed
map positions of A and B. Teal marks items present in the displayed Detailed
prefix. Grey tiles outside that prefix carry no information about reservations
beyond C. Without Detailed, the controls show the input layout with unknown
coverage. The table retains original list positions and displays each consumer's
map slot, instance and section, geometry and material. Hover for the first
triangle, indices and local and world positions. Gold marks the selected section.
Its check uses the publication's own inputs. Rebinding B expires an existing B
track, even across a switch back to the same geometry. Select again to follow
the new interval.

At C = 8 expect two tested and passed, 12 requested, eight retained and four
lost. Either cube may contribute the first six. Statistics supplies counts only.
Off omits the request. A pending group, a full budget and a failed read are
separate states. Inspection choices do not select the rendering path.

### Mesh in the window and file replay

Choose `--mesh` with an explicit UUID or LUID at launch for Work Under
Pressure. The host requires one matching Mesh adapter and validates the
deployed programs. Failure stops the run. The view uses a single bucket,
no frustum culling and no directional light. Mesh clears to linear RGBA8
(2, 3, 6, 255) before sRGB encoding. C now limits both rendering
and Work. C = M uses full capacity. Smaller C deliberately permits
truncation, and C = 0 records no indirect draw. A recorded indirect draw
does not tell you the GPU group count. `--no-work` disables inspection
without changing the rendering choice.

Use the same window executable for `--offscreen`. This option needs a
pressure recording, its sidecar and a fresh output directory. It creates
no window or swapchain. The separate `origo-foundry-offscreen` experiments
keep their own command line. For example, run the following with a matched
adapter and the window build described below. Change B's binding, try a
deferred pair and restore B before closing the first run.

```powershell
$f = "apps/geometry-foundry"
& $exe --backend vulkan --adapter $adapter --pressure --mesh --out "$b/edit"
$plan = @("--backend","vulkan","--adapter",$adapter,"--replay","$b/edit/recording.txt")
& $exe @plan --mesh --exit-at-end --window-diagnostics --out "$b/repeat"
& $exe @plan --mesh --offscreen --out "$b/image"
& $exe @plan --mesh --offscreen --no-work --out "$b/unobserved"
& $exe @plan --offscreen --out "$b/direct"
python -I -B -S "$f/tools/compare_storm.py" "$b/edit" "$b/repeat"
python -I -B -S "$f/tools/compare_storm.py" "$b/repeat" "$b/image" --hidden-right
python -I -B -S "$f/tools/compare_storm.py" "$b/repeat" "$b/unobserved" --hidden-right --allow-disabled
python -I -B -S "$f/tools/compare_storm.py" "$b/repeat" "$b/direct" --hidden-right
```

The shared plan stays at version 1. Each launch independently selects
its rendering path and destination. **Save + replay** preserves the live
path. Pressure journal version 2 binds each scene and composite to a Run,
operation, graph, submission and queue point. A skipped acquisition publishes
nothing. A rejected Present retries the same image. The reader requires
one output per publication, a completed run and, for windows, a Presented
result. It checks the original Work order, camera, light selection, capacity,
recorded draws, producer point and leased color revision. A window supplies
no pixel bytes. File replay writes tightly packed sRGB RGBA8
`color-<sequence>.rgba` images and SHA-256 digests with no presentation
result. For Mesh the reader tests stable pixel centers against the two
rotated cubes, using the run's own Detailed prefix when available. Otherwise
a single legal prefix must explain the samples. Direct images have size and
digest checks only. The comparison covers the shared plan and observations,
not equality of image bytes or GPU execution identities across runs.
Keep the original run directories and external digests together. The journal
alone cannot authenticate a rewritten package, recover GPU parameters,
group tables or visibility, or prove what reached the display.
Old pressure journals retain their Direct checks without version 2 claims.
Unknown versions fail.

For CPU coverage build `origo-foundry-pressure-record` in a testing window
build with Vulkan and SPIR-V. Run `ctest --test-dir $b -C Release -R
'^origo-foundry-pressure-replay$' --output-on-failure`. The test drives the
host on TestDevice with scripted readbacks, acquisition and presentation.
It does not start a GPU or desktop window. It also exercises cancellation,
output rejection, invalid deployment, mismatched source identities and recovery.

### Repeat

**Save plan** writes a `.pressure` recording and its required `.views` schedule
in the working directory. Keep both. **Save + replay** also starts a new Run
from that history, with fresh bindings and no recorded winners supplied to the
GPU. Close after the replay ends. With `--out`, compare the original directory
and its `repeat` subdirectory. When switching from Storm with `--out`, use
the `pressure` subdirectory as the original. Without `--out`, save the plan
and run it twice with distinct output paths to compare the two new Runs.

When the window remains open at the end, the last output includes the settled
read-only panel for that publication, even on a one-view schedule. For an
admitted observation the host waits for the last producer before composing that
output. The journal marks this last view with `terminalPanel`. Unobserved views
and unattended `--exit-at-end` replay do not need this wait.

```powershell
$f = "apps/geometry-foundry"
python -I -B -S "$f/tools/compare_storm.py" "$b/cubes" "$b/cubes/repeat"
& $exe --backend vulkan --replay "$b/cubes/recording.txt" --exit-at-end --no-work --out "$b/plain"
python -I -B -S "$f/tools/compare_storm.py" "$b/cubes" "$b/plain" --allow-disabled
```

The reader verifies each original order with the [offscreen checks](#two-cubes-under-pressure)
before comparing Runs. A legal truncated prefix can differ in membership.
Full lists must agree by section. It reports gaps separately. A missing required
delivery, invalid list or incorrect consumer fails with the Run and publication.
The comparison uses source positions and matrices in FP32 and a world tolerance
of 0.00001 m. It does not compare presentation pixels or establish timing parity.
A plain CPU recording without a sidecar continues to use Storm's per-tick path.

For the repeatable control, start with the above fresh C = 8 Run. Select B4,
scan, increment past 12, then run a pair at 6 and another at 12. Wait for each
recovery. Merge B, select B4 again, restore B and select B1. Try Statistics, Off
and Detailed before saving and replaying. Run the disabled replay above. In a
separate live Run with `--pressure --work-budget 3168 --out "$b/complete"`, repeat
both pairs, wait for recovery and close. Use a new controls directory.

```powershell
python -I -B -S "$f/tests/check_window_pressure.py" "$b/cubes" "$b/cubes/repeat" `
    "$b/plain" "$b/complete" --controls "$b/mutations"
```

The controls build synthetic copies only. The CPU-only `origo-foundry-pressure`
test also enumerates 238 paired card orders and removes the continuity check
temporarily inside the test to demonstrate the splice and skip failures.

## Beyond the Frustum

Build [the window](#geometry-storm). Start Geometry Storm from Hub or the standalone
executable, then choose **Beyond the Frustum**. To launch directly and keep evidence,
run the following from a writable directory. Use a new path for each Run.

```powershell
& $exe --backend vulkan --frustum --out "$b/space"
```

### Create a track

The initial cube is at (3, 0, −4) m. **Step** advances the track by one sample.
**Play** moves the object across the locked camera while the scene draws directly.
**Pause** shows a separate inspection drawing. Changing a parameter while paused
submits the new sample. The CPU recording creates three persistent carriers at
tick 1. The paired view plan stores their spatial experiment, including a double
position or signed gap in micrometres, lens controls, culling, capacity and Work
mode per publication. The experiment replaces the carriers' default poses.
Publication number is the track coordinate. Idle investigation does not advance it.

| Track | Try this |
| --- | --- |
| Crossing the Boundary | Pick a plane and move Track from 3 to 6.5 m. The unit-slope right-plane maximum is 6 minus the track value. The cube touches at 6. Near moves its centre along z. |
| No Corner Inside | At Track 0 the board spans the view without any corner inside all five planes. Compare the eye inside, a box crossing the eye, a flat asymmetric plane, a distant cube, rotation, non-uniform scale, mirror and shear. |
| The Last Bit | Change the eye from 0 to 1,000,000 m along each axis. Compare 10 µm and 10 mm gaps. Positive gaps move outward. Vary aspect, scale, vertical field of view and near distance separately. |
| Boundary + pressure | Enable A, X and Y with 6, 2 and 6 sections. Try C = 14, 6 and 0. A is inside and X and Y start just outside opposite planes. |

**Sweep** starts a 156-view sequence of culling-off/on pairs. It uses Detailed
at C = M = 14 through the spatial cases and then varies C in the last group.
`--no-work` still suppresses all Work requests. Pause and step through the sweep
or stop it to edit individual settings. The completed sweep ends at zero capacity.
The observer and selection are local to the window.

### Investigate a publication

Orbit the wireframe with **Top**, **Side**, **Oblique**, yaw, tilt and zoom.
Blue rays extend beyond the illustrated distance. Gold marks the selected body.
This drawing projects the accepted boxes and inverse delivered lens into an
independent orthographic view. It uses a separate UI output, never a second
scene submission or a second use of the original color lease. A missing Work
result supplies no delivered lens. The appearance of a box says nothing about
pixel coverage.

Select A, X or Y in the right panel. Hover a plane for its unrounded maximum
and rejection threshold. The reference multiplies each local corner by the
object matrix and then the clip matrix in double. It tests w ± x, w ± y and
w − z before division. There is no finite far plane. All five maxima nonnegative
require retention. A maximum below −2 margins requires rejection in the absence
of numeric fallback. Other outside values are in the boundary band. Each margin
is 32 × 2⁻²⁴ times the corresponding absolute term sum before cancellation.

The logical default is a 90° square lens with near distance 1 m. The same-size
composite requires a window-sized target, so the affine view compensates for
window aspect along x. The direct image fills that rectangle. The journal keeps
the actual returned FP32 view and clip matrices, lens and extent. Each body has
the immutable geometry bounds passed at creation and its accepted FP32 transform.
The primary enabled body also has a publication receipt for section zero. The
other bodies use the host edit history. There is no independent GPU box readback.

Detailed shows the fixed decision and actual compact index for each section,
then the original list and same-index reads. Hover for consumer attributes.
Missing sections of a partially visible block were truncated. Where the prefix
does not settle membership, expected or unknown is shown. The fixed path cannot
resolve an ambiguous append decision. Statistics gives counts only. Off omits
Work. A fallback count belongs to append and does not locate a particular
object in a multi-object sample.

### Replay and check

**Save plan** writes `.frustum` and its required `.views` file. **Save + replay**
starts a new Run with the same view schedule. Keep the recorded window sizes.
Close when complete. If started through Storm with `--out`, look under its
`frustum` subdirectory. Without `--out`, keep both plan files and use two new
output directories with `--replay`.

```powershell
$f = "apps/geometry-foundry"
python -I -B -S "$f/tools/frustum_window.py" "$b/space" --report "$b/planes.json"
python -I -B -S "$f/tools/compare_storm.py" "$b/space" "$b/space/repeat"
& $exe --backend vulkan --replay "$b/space/recording.txt" --no-work --exit-at-end --out "$b/plain"
python -I -B -S "$f/tools/compare_storm.py" "$b/space" "$b/plain" --allow-disabled
```

The reader checks each Run in original order before comparing. It reports the
first unsupported input, producer, plane, section or count combination. For a
truncated list it counts whole mandatory and observed blocks, including any
missing tail of the last one. A subset of the remaining boundary candidates must
explain both passed instances and total demand. The bounded search returns
unresolved if it exhausts its budget. Its answer gives no hidden reservation
positions. Work off, incomplete evidence and known incorrect decisions are
distinct. Image and performance comparisons require separate evidence.

For the recorded regression run **Sweep**, wait for C = 0, switch through
Statistics, Off and Detailed, then **Save + replay**. After the disabled replay
above, pass a new directory for synthetic damage controls.

```powershell
python -I -B -S "$f/tests/check_frustum.py" "$b/space" "$b/space/repeat" "$b/plain" "$b/controls"
python -I -B -S "$f/tests/frustum_cases.py" core
python -I -B -S "$f/tests/frustum_cases.py" extended
```

## Constant Effective Work

Start Geometry Storm independently or through Hub. Use **Constant Effective
Work** in the right panel. The host records a short flight and opens a
read-only timeline. Each row selects the submitted population and its original
list. Drag **Raw position** to compare the item with its consumer. **Follow**
jumps to the selected section when it survived truncation. Confirm the old
owner with **Bookmark: B at crossing**, then switch to **New owner**. Each
selection uses that publication's object and instance generation. Follow the
original scene and slot through vacancies. **New owner** selects the first
published successor, which need not be in the final view. On a vacant row
the panel labels the resident as context. A moving owner keeps its original
mapping range until removal. The offline reader also reconstructs slot
history for older recordings, without changing their recorded section.

The flight runs at 60 Hz. Two unit cubes share one six-section geometry.
The recording uses `configure-aligned` to disable random initial yaw. Existing
`configure` events still sample yaw. A stays inside. B starts inside at T1,
passes beyond the right plane by T25 and touches the ground at T35. T36 is
a separate allocation after collection. The first three views can all consume
six sections for different reasons. At T1 the other block's starting position
is unknown. At T25 B still has a published binding. At T35 it has none.
The direct image and the Work consumer are independent.

The independent entry uses a square client. A rectangular window compensates
horizontal scale in the view matrix to keep the same clip-space test. The
reader checks the delivered matrices. Use the square entry for an identity
view. Use `--paused` to hold each of the first three pictures until **Enter**.
The last picture gives way to the timeline. Closing early cancels the plan.

Build the window as described below. Include `graph_capture` in
`ORIGO_APP_COMPONENTS` with Capture and Capture IO enabled for snapshots.
Also build `origo-capture-mcp` and `origo-capture-reader`. Use a fresh output
path for each Run. Without `--out`, the window prints its generated
`Foundry/work-<Run>` directory relative to the working directory.

```powershell
$app = "apps/geometry-foundry"
$exe = (Resolve-Path "$b/origo-foundry.exe").Path
$base = @("--constant-work","--backend",$api,"--adapter",$adapter)
& $exe @base --out "$out/pair" --paused
$repeat = @("--replay","$out/pair/recording.txt","--exit-at-end")
& $exe @base @repeat --capacity 12 --allow-gap --out "$out/gap"
& $exe @base @repeat --work-budget 3168 --out "$out/six"
& $exe @base @repeat --work-budget 3168 --capacity 12 --out "$out/full"
& $exe @base @repeat --collect-after-removal --out "$out/late"
& $exe @base @repeat --no-work --out "$out/direct"
& $exe @base --rain --exit-at-end --out "$out/rain"
```

Use **Replay C=6** and **Replay C=12** for new Runs with the same events
and 3,168 B. The panel points to both submissions at the first effective
count or coverage change. **Budget gap** allows the second observation to
fail admission. The two submissions before the first collection need 1,824 B
at C=6 and 3,168 B at C=12. Without `--allow-gap`, a short budget fails before
device creation. With it, the rejected observation has no Work copies.
The dispatches still execute. A new Run can collect fresh evidence, never
repair an old gap. Matching coverage alone cannot attribute timing changes.
`--no-work` retains the direct path and omits the entire Work request.

**Collect after removal** moves the unpolled pair to T25 and T35. Compare
`early` with `view-2` to see the same publication before output and after
delivery. The default pair freezes `view-1` early instead. No extra image or
GPU lease is retained. **Crossing rain** uses two waves of 32 moving cubes,
M=198 and a separate 9,120 B pair budget. Repeat with `--rain` and that
recording. These are bounded investigations of four or seven publications.

### Share a crossing

Select **Share bookmark** after settlement or pass `--share-bookmark` at
launch. Copy the exact endpoint from the window or stdout. The local named
pipe grants one immutable crossing to the current Windows logon and user.
The endpoint pins application, process, session, backend, Run and device
generation. No operation moves the user's cursor. **Revoke** retires the
endpoint. A new grant or Run needs a fresh client. `--restricted` denies
access even with an explicit grant. Already delivered copies stay readable.

```powershell
$adapterTool = "$b/capture-mcp.pyz"
$access = @("$app/tools/study_access.py",$adapterTool,$endpoint,"$out/pair")
python -I -B -S @access --mode shared_selection
python -I -B -S @access --mode open_snapshot
python -I -B @access --mode mcp --reports "$out/pair/reports"
```

The last command is a launch specification for a local MCP stdio client.
Use the [Capture SDK environment](../../src/devtools/capture/mcp.md) or
use `-S` for the bounded synchronous stdio subset. Both call the same
grant checks and Capture tools. Only use trusted local adapter code.
`shared_selection` and `open_snapshot` take no arguments. Omit `--reports`
for read-only access without a return directory. To return a finding, call
`write_report` with the open handle and the five Capture report fields.
**Open report** in the same Run validates the saved identity and evidence
and returns to the old B. The report is separate from the host's journal.

### Return both sides of the first difference

For a complete two-cube investigation, use **Share T1** to replace the
crossing grant with a separate first-view endpoint. The ordinary launch
flag shares only the crossing. Each endpoint grants exactly one selection.
Use the fresh endpoint and matching Run directory in both clients.

~~~powershell
$first = @("$app/tools/study_access.py",$adapterTool,$endpoint,$run,"--first")
python -I -B -S @first --mode open_snapshot
python -I -B @first --mode mcp --reports "$run/reports"
~~~

Call the MCP tools described above and return an independent T1 report.
Choose **Open T1** to validate and pin the finding. **Replay C=12** starts
a new Run, with the old endpoint retired. Share T1 again, launch new clients
with the new endpoint and path, then return the second report. **Open pair**
rechecks both reports before displaying the findings at T1. An invalid
report leaves the cursor in place. Neither a gap nor a disabled observation
can supply the complete pair. Original T25 reports remain separate.

### Recheck a relocated investigation

Close the window and copy the complete Run directories. No device or live
endpoint is needed. The adapter archive also provides the shared Python reader.

```powershell
$reader = "$app/tools/constant_work.py"
python -I -B -S $reader "$out/six" "$out/full" --reader $adapterTool
python -I -B -S $reader "$out/pair" "$out/gap" --reader $adapterTool
python -I -B -S $reader $left $right --reader $adapterTool --first-reports
python -I -B -S "$app/tests/check_study.py" "$out/full" $adapterTool
python -I -B -S "$b/capture-reader.pyz" $report --open-report --selection "$out/pair/bookmark.json"
```

The first command checks each original order and same-position consumer
before comparing Runs. The second reports the first coverage gap and returns
3. The third command takes the two independently reported Run directories.
A complete investigation returns 0. Missing required files, incompatible
versions or contradictions return 1. Direct-only and Capture-disabled plans
return 3 for incomplete joint evidence. Inspect the raw journal for costs,
edits and delivery positions. The comparison lists the first difference in
delivery position separately from coverage and counts. For a recorded sweep
with pair, gap, late and rain subdirectories containing record directories,
append *--sweep PATH* to check_study.py. Supply *--reports LEFT RIGHT* there
to exercise damaged T1 reports on copies of both sides. Work alone cannot explain a pixel. Use a
separate image tied to the original presentation for pixel questions.

## Geometry Storm

Build the Windows host independently of Viewer and Hub. From a developer PowerShell
at the repository root, use a fresh directory and the Ninja generator.

```powershell
$b = "build/storm"
cmake -S . -B $b -G Ninja -DCMAKE_BUILD_TYPE=Develop -DBUILD_TESTING=OFF `
    "-DCMAKE_USER_MAKE_RULES_OVERRIDE_CXX=$PWD/cmake/Develop.cmake" `
    -DORIGO_BUILD_VIEWER=OFF -DORIGO_BUILD_FOUNDRY=ON -DORIGO_BUILD_FOUNDRY_WINDOW=ON `
    -DORIGO_ENABLE_VULKAN=ON -DORIGO_ENABLE_D3D12=ON -DORIGO_BUILD_SHADERC=ON `
    -DORIGO_BUILD_RENDERGRAPH=ON -DORIGO_BUILD_RENDER=ON -DORIGO_BUILD_PROFILING=ON
cmake --build $b --target origo-foundry
$exe = (Resolve-Path "$b/origo-foundry.exe").Path
& $exe --backend vulkan --paused --out "$b/live"
```

For [device verification](../../TESTING.md#acceptance) use `--adapter <UUID-or-luid:hex>`
to select one adapter. For D3D12 use `--backend d3d12` and deploy the Debug Layer
with `ORIGO_DEPLOY_D3D12_DEBUG_LAYER=ON` for local validation. Keep `SceneShaders/`,
`DevtoolsOverlay/` and (for D3D12) `D3D12/` beside the executable. Program digests
are checked before showing the window. Use `--window-diagnostics` for a nonactivating
window and per-publication console output. The [Hub](../hub/README.md) entry is
optional. The CPU and offscreen executables do not link the window library.

### Create and inspect

Start unpaused for continuous simulation. Click between the panels to emit at the
ray intersection with the horizontal plane 0.5 m above the grid. Dragging cancels
the click. Both endpoints must belong to the viewport, even on a short move.
Leaving the viewport, losing capture before release, focus changes and swapchain
rebuilds invalidate an unfinished gesture. Adjust the shape, burst, rate, lift and spread. **Start / update rain**
commits the current parameters and starts the rate. **Stop rain** stops future
emissions. **Clear survivors** removes living objects on the next tick.
Paused commands retain their order. Press Space or use **Pause** and **Resume**.
**Step one tick** advances one tick and stays paused. The live host limits
catch-up to four ticks per display and discards excess elapsed time.

For a small investigation start with `--paused` at the default window size.

1. Drag across the grid and release. Choose **Single cube preset**, click the center
   once and step. One object appears.
2. Switch to **Inspect**, click the center and use **Bookmark**. The CPU pick tests
   published transforms, local bounds and triangles. The nearest hit wins, with
   stable object and section order for exact ties. The right panel shows the
   preceding publication and the latest delivered Detailed result with its sequence.
3. Clear and step. Launch a burst from the panel and step again. The bookmarked
   object has died. Its slot can be reused with a new generation. **Recall bookmark**
   restores the historical selection. A stale query never resolves to its successor.
4. Start rain, step twice, stop rain and step once. Click **Save replay**. Close
   after the last step. The button writes a complete prefix in the working directory.
   An `--out` directory must be new. It receives the final recording and comparison
   material on clean exit. Step through queued input before saving or closing.

Recovery tracks the last transient admission, the first tick with only persistent
survivors and the first successful publication after draining. An object is transient
if it has a lifetime limit, positive gravity or downward velocity. Only measured
reclamation counts establish recycling. No timing recovery threshold is assumed.

### Repeat and compare

```powershell
$app = "apps/geometry-foundry"
& $exe --backend vulkan --replay "$b/live/recording.txt" --out "$b/repeat" --exit-at-end
python -I -B -S "$app/tools/compare_storm.py" "$b/live" "$b/repeat"
python -I -B -S "$app/tests/check_storm.py" "$b/live" "$b/repeat"
```

The second check expects the six ticks above, including the center hit. Add
`--controls <new-directory>` to check whole-instance block permutations and
deliberately damage section order, selected inputs and stale bindings. Use a new
output directory per attempt. Replay creates a new Run. Keep the `.views` file
with the CPU recording. It binds the canonical events to the published ticks and
client extents, including repeated paused views. A different extent fails replay.
A scheduled replay saves the full validated plan before the first view, its SHA-256
and the planned publication count. A CPU recording alone uses one view per tick
starting at zero. Its recorded plan count includes that initial view. Window recipes
support capacities from 1 through 8,192. Use a fixed viewport. The camera and
geometry palette belong to this build. UI focus, selection and wall time are local
to each visit.

Closing a replay before its last planned view returns 130, even if the world has
already reached its final tick. The host still settles the output and pending Work.
The final journal row records the actual publication sequence, resource closure and
a separate completion or cancellation status. The reader verifies the sequence
against the original plan. Older live recordings with their plan remain readable.
A legacy replay without a plan or explicit per-tick mode cannot establish completion.

To check early exits, start the same scheduled replay twice. Close once on reaching
the last tick and once one view before the end. Use a recording with paused repeats
at the end. Pass each resulting directory as `--cancelled <directory>` alongside
`--controls` in the second check. The checks also change the terminal status and
declared count independently of the sealed plan.

`ticks.txt` contains the complete CPU checkpoints. `journal.jsonl` connects stable
object IDs to instance and mesh generations, publication and output points, UI draw
counts, pick inputs and Detailed section consumption. The reader checks the selected
section using the submitted column-major transform and first indexed vertex.
`--no-work` disables Detailed observation. Use `--allow-disabled` to compare only
world and publication evidence in this case. Use `--prefix <saved.txt.views>` only
for a shorter button save followed by extra paused displays of the same last tick.
The reader reports the first differing input line, checkpoint or publication. It
checks contiguous, complete instance blocks with local sections in ascending order
from zero before allowing whole-block permutations. Every live Detailed selection
must match exactly one consumed section of the original binding. The reader
requires complete presented outputs. Compare
pixels separately at the same tick and extent outside the panels with matching
selection markers. The journal does not contain screenshots.

### Small controlled comparisons

Use a profiling-enabled build for scene counters. These diagnostic samples check
counts. Recording every section and serializing each frame affect throughput and
storage. The host waits for its preceding graphics point before reuse and drains
outstanding observations before device shutdown.

```powershell
python -I -B -S "$app/tests/storm_cases.py" write "$b/inputs"
foreach ($case in "still","one","moving","none","half","all","peak") {
    & $exe --backend vulkan --replay "$b/inputs/$case.txt" --exit-at-end --out "$b/cases/$case/record"
    if ($LASTEXITCODE) { throw "Storm failed for $case" }
}
python -I -B -S "$app/tests/storm_cases.py" check "$b/cases"
```

Four six-section cubes move in groups of zero, one or four. Replacement cases
warm eight slots, drain four and replace zero, two or four moving instances at T4.
The peak case adds 28 short-lived cubes at T3 and returns to the same four survivors
as **one** at T5. Include that deletion publication in recovery. Compare table
bytes, mapping visits, consumed sections and survivors through T8.
`editUs` measures scene edits and edit logging. `prepareUs` includes that interval
through view submission and counter collection. Both include instrumentation and
exclude presentation. They do not establish device time or steady-state cost.

### Replay without panels

For an unobstructed Geometry Storm replay use `--hide-controls` with `--replay`
and `--exit-at-end`. The same camera, scene submissions, Work plan, composite
and presentation run without the control panels, grid or selection overlay.
The window still initializes its UI resources. Closing the window early cancels
the replay as usual. Automatic Pressure replay also accepts this option. Live input, paused starts,
Frustum and the joint investigation require their controls.

```powershell
& $exe --backend $api --adapter $adapter --replay "$original/recording.txt" `
    --exit-at-end --hide-controls --out "$out/clean"
python -I -B -S "$app/tools/compare_storm.py" $original "$out/clean" --hidden-right
```

The option on the reader requires a matching header and zero UI draws on every
output of the right replay. The ordinary reader continues to require UI draws.
Keep the original sidecar next to the recording. Compare the pixels behind
panels separately. The offline comparison checks the published inputs and Work.

## Continuous offscreen trials

The top-level Windows test target `origo-foundry-cycle` uses the offscreen
host's deployment, device selection, Scene Adapter and output path. Use the
[offscreen configuration](#windows-offscreen-replay) with
`-DORIGO_BUILD_PROFILING=ON -DORIGO_ENABLE_PROFILING=ON`, Capture, Capture IO,
`app_entry;graph_capture` and testing enabled. Viewer, Hub and the Foundry
window can all be off. Choose an explicit adapter and a fresh directory.
Reserve the device for the entire run. Leave validation layers and GPU tools
off for measurements. Keep the native log, executable, shader deployment,
input plans, all results and environment with the batch.

```powershell
cmake --build $b --config Release --target origo-foundry-cycle
if ($LASTEXITCODE) { throw "Build failed" }
$cycle = "$b/apps/geometry-foundry/bin/Release/origo-foundry-cycle.exe"
$audit = "$app/tests/qualification.py"
python -I -B -S "$app/tests/qualification_cases.py"
if ($LASTEXITCODE) { throw "Reader checks failed" }
New-Item -ItemType Directory $out -ErrorAction Stop | Out-Null
python -I -B -S $audit cycle "$out/short.json"
if ($LASTEXITCODE) { throw "Plan failed" }
& $cycle $api $adapter "$out/short.json" "$out/short" *> "$out/short.log"
if ($LASTEXITCODE) { throw "Cycle failed" }
python -I -B -S $audit verify "$out/short"
if ($LASTEXITCODE) { throw "Unqualified cycle" }
```

Start with 32 rounds. After checking the drain and resource history, generate
separate plans with `cycle path.json --seconds 1800` and then `--seconds 7200`.
Run each plan in a new process. The timed plans pace each 20-step round at
about one third of a second and keep the same scene and device throughout.
They are endurance tests. Monitor process memory and handles separately.
Each round starts a new world, changes capacity through 7, 0, 64 and 3072,
stops emission, expires the last objects and drains the outputs, readbacks
and timing pages. The first binding and count readback survive removal.
The second ticket request must be refused while the first is outstanding.
The alternating cohort, geometry and polling sequence repeats every four
rounds. Some rounds deliberately run out of Work observation groups. The
GPU still generates and consumes work. A missing copy gives no item evidence.

For continuous comparisons choose `storm`, `pressure`, `space`, `wide` or `lab`.
Generate a fresh plan set and preserve the printed order. The first contrast
measures A/A noise. Five independent blocks alternate ABBA and BAAB.

```powershell
$group = "pressure"
$order = python -I -B -S $audit plans "$out/plans" $group
if ($LASTEXITCODE) { throw "Study plan failed" }
foreach ($name in $order) {
    & $cycle $api $adapter "$out/plans/$name.json" "$out/$name" *> "$out/$name.log"
    if ($LASTEXITCODE) { throw "Trial failed for $name" }
}
python -I -B -S $audit analyse $out $group
if ($LASTEXITCODE) { throw "Incomplete study" }
```

One unit is a scene submission plus its output, with two rotating targets.
After 120 warm units and a drain, the host times 300 units (600 for the longer
batch). It retains normal reuse waits and writes the batch after collection.
The clock starts at zero. `t1` ends at the last submit return, `t2` confirms queue
completion and `t3` closes observation. `exportNs` measures final serialization
and flush from that boundary. Only complete batches get per-unit throughput.
The reader checks the frozen plans, inventory, coverage and ordered intervals.
It resamples whole blocks and reports differences by direction. Its noise test
alone cannot qualify a comparison. Check the native device, binding path,
binary, validation settings, actual work, drift and contention independently.
Keep window experience, paced endurance and offscreen timing results separate.
