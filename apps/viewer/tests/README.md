# Viewer tests

Run PowerShell from the repository root. Start with the [Python checks](#without-a-build-or-gpu)
or [build the Viewer](#build-and-run). For interactive controls, see [Origo Viewer](../README.md).

Windowed builds with tests register `origo-viewer-entry`. Run
`ctest @tests -R '^origo-viewer-entry$'` to check that the window-only entry rejects
non-window requests and command-line help still works after each rejection.

## Choose a check

| Change | Checks |
|---|---|
| Command line or stdout | [Command output](#command-output) |
| Camera, scene edits or presentation | [Window and offscreen checks](rendering.md), [First World pixels](rendering.md#first-world-offscreen-check) and [binding inputs](rendering.md#binding-inputs) |
| Courtyard rendering, shaders or Work | [Regression matrix](acceptance.md#offscreen-courtyard-regression), [recorded inputs](acceptance.md#recorded-shader-inputs) and [image baselines](acceptance.md#courtyard-image-baseline) |
| Backend, adapter or driver | [Device acceptance](acceptance.md#device-acceptance) |
| Submission tracking or readbacks | [Submission evidence](capture.md#submission-evidence), [one-shot Work](capture.md#one-shot-work), [frozen executions](capture.md#frozen-execution-handoff) and [replay receipts](rendering.md#offscreen-execution-receipts) |
| Investigation, sharing or MCP | [Investigation panel](capture.md#investigation-panel) and [live queries and handoff](capture.md#live-submission-queries) |
| Frame limit, VSync or input | [Window frame pacing](frame-pacing.md) and [Profiler exports](profiling.md#window-profiler-checks-and-archived-exports) |
| Instrumentation or measurements | [CPU profiling](profiling.md#offscreen-cpu-profiling), [measurement reports](profiling.md#measurement-reports-and-window-profiling), [recording overhead](profiling.md#checking-recording-overhead) and [Capture costs](profiling.md#capture-cost-comparisons) |

## Without a build or GPU

Run the Python tests and verify a checked-in measurement report.

```powershell
python -B -m unittest discover -s apps/viewer/tests
python -I -B -S tools/capture/measurement.py --report src/devtools/capture/tests/viewer-window-fifo-v3.json
```

Expect one member, `stop=complete` and `success=True`. The report records
uncapped frame starts and FIFO presentation. The original VSync request is unknown.

## Recorded graph commands

For a Windows engine build with Viewer, its window, tests and the Vulkan shader profile,
build `origo-viewer-window-tests`. Run the CPU checks using the [build variables](#build-and-run).

~~~powershell
ctest @tests -R '^origo-viewer-(graph-commands|window-settlement|scene-consumption)$' --no-tests=error
~~~

`origo-viewer-graph-commands` compares recorded arguments in memory and checks the Viewer
JSON projection with a mixed command sequence. The fixture runs without a device.
`runSchemaVersion` stays at 5. New graphs declare `commandSchemaVersion: 1` and each
command carries a `kind` and one payload.

| Kind | Payload |
|---|---|
| `dispatch` | `groups` with three direct dispatch counts |
| `draw` | `draw` with the first vertex, vertex count, first instance and instance count |
| `mesh-indirect` | `meshDraw` with `argumentAccess`, `offsetBytes`, `sizeBytes`, `viewport` and `scissor` |

`argumentAccess` indexes the pass's access list. The byte range locates a device-read
record. Actual mesh group counts remain unknown. Each rectangle has `x`, `y`, `width`
and `height`. Shader inputs stay associated with their original command.

The [courtyard reader](run_courtyard_capture.py) also accepts untagged v5 commands
with exactly one legacy payload (`groups` or `draw`). It rejects unknown schema versions,
unknown kinds and mismatched payloads. The direct courtyard recipe and the frozen
section proof cannot establish an indirect draw. With Capture enabled, the window
settlement test checks that the latter reports failed command evidence and recovers
on a valid direct record. These checks do not enable mesh rendering.

### Fixed view consumption

The CPU test `origo-viewer-scene-consumption` uses the deployed programs and a
scripted device. It records Direct, full Mesh and zero-capacity Mesh through
the window output path, including skipped acquisition and recovery. It also
checks damaged copies. These records do not establish device support or pixels.

For a qualified adapter, save combined stdout and stderr and the exit status
of each independent Viewer run. Use `--backend <backend> --adapter <id>
--courtyard-shot overview` plus either `--capture-offscreen <fresh.ppm>` or
`--window-diagnostics`. Close the window after presentation. Keep validation
enabled. Check each complete native log offline with the original selector.

~~~powershell
python -B -E -S apps/viewer/tests/scene_consumption.py $log --host offscreen --backend $backend --adapter $id --producer mesh --strict-validation
~~~

Use `--host window` for window logs. Choose `direct` for the default lit view,
`direct-unlit` for `--directional-light off` and `mesh` for `--scene-producer mesh`.
Match `--mesh-capacity 0` with reader option `--capacity 0`. Add `--statistics`
when the run requested Statistics with matching capacity. Compare unlit
outputs using frozen inputs and keep the default lit control separately.
For `reverse` and `reverse-edited`, pass the same shot to the application
(`--courtyard-shot`) and the reader (`--shot`). The reader checks the camera,
animation phase, creation and edit revisions, and the uploads on both frames.
Record qualification, image checks, layer reports and exact programs as
separate evidence. Use the [Hub reader](../../hub/tests/README.md#checking-mesh-reentry)
for a process containing several Viewer visits.

The reader checks the Mesh argument, visibility attachment, resolve sampling,
export producer and composite import. A submitted command leaves GPU group
and triangle counts unknown. A zero-capacity clear has no recorded draw.
The reader reports graph-local producer indices alongside scene and output
points. It does not replace the external application's linear color and
lease checks or the packaged Direct comparison.

### Interactive courtyard consumption

The same CPU test also records unlit Direct and Mesh with a scripted device
(`origo-viewer-window-tests --record-dynamics <SceneShaders>`). It moves and
resets the camera, skips output on the edit, draws the same scene again, turns
the sculpture, pauses it, restores the original transform and repeats. The
extra scene graph belongs to this fixture. It checks instance sources, calls
and output imports without starting a real window or reading back work.

For a qualified device, record a separate native log for each visit. Use
`--courtyard --animation-time 0 --window-diagnostics`, the explicit backend
and adapter, default pacing and the initial 1000 × 780 client. Keep validation
active. Run once with `--directional-light off` and once with
`--scene-producer mesh`. Add `--geometry-work auto` to exercise Statistics.

1. After the initial ring probe, enable **Inspect graphs**. When using
   Statistics, turn it off. Orbit by dragging from (580,300) to (604,316)
   and wait for presentation. Reset the camera, then re-enable Statistics
   if requested. Allow a few frames between actions.
2. Select **Amber block**, wait for its GPU probe, set X to 5 and apply.
   After the edited probe, enable **Animate sculpture**. Select **Standing
   ring** to play, then **Amber block** to pause after a few frames.
3. Wait for the paused probe. Disable animation, set X back to -3.4 and apply.
   Keep the paused rotation. Wait for the restored probe and a repeated frame,
   then close. Check process exit and replay each complete log offline.

~~~powershell
python -B -E -S apps/viewer/tests/courtyard_dynamics.py $log --backend $backend --adapter $id --producer mesh --statistics
~~~

Use `direct-unlit` for the unlit control or `direct` for default lighting.
Omit `--statistics` for a visit without a work request. This recipe expects
every acquisition to present, with no resize or observation budget misses.
Interactive logs contain presentation and probe receipts, plus pass names
while inspecting. They omit graph snapshots and window pixels. Probe positions
prove table contents for the sampled objects. Use the fixed offscreen captures
for RGB comparisons. Color revisions can repeat across textures, so always
match the scene, sequence, revision and submission point too.

The `origo-capture-compare-courtyard` test also checks the packaged offscreen reader
and graph comparison together. To run just that case from a clean checkout, set
`$task` to a fresh [isolated task directory](../../../AGENTS.md#build-and-verification-storage)
and run these commands from the repository root. This case only needs Python.

~~~powershell
$compare = Join-Path $task capture-compare.pyz
python -B -I -S tools/capture/build_reader.py $compare --compare --viewer-tests apps/viewer/tests
python -B -I -S apps/viewer/tests/check_courtyard_comparison.py Comparison.test_command_versions $compare
python -B -I -S -O apps/viewer/tests/check_courtyard_comparison.py Comparison.test_command_versions $compare
~~~

The test builds two frames from the courtyard reference. It compares old records with
both a single tagged output and fully tagged frames in both directions. The original
receipts must stay intact. Changing only the composite draw's `firstVertex` must change
the business result. Invalid output commands must fail before comparison, and the
next valid input must compare equal.

## Build and run

Choose the [build options](#build-variants) for your check, then run the
[Develop setup in TESTING.md](../../../TESTING.md#running-origo-checks).
It defines `$build`, `$config` and `$tests`. For VS 2022, replace
`windows-vs2026-x64` with `windows-x64`. Continue in the same session.

```powershell
$viewer = "$build/$config/origo-viewer.exe"
ctest @tests -L '^viewer$' -N
```

`-N` lists the registered tests. Choose Core or Extended below. Both can use a GPU.
The guides also cover related RenderGraph, DevTools and Capture tests.

```powershell
ctest @tests -L '^viewer$' -L '^core$'
ctest @tests -L '^viewer$' -L '^extended$'
```

### Producer selection and deployed programs

With either the engine or standalone build, build `origo-viewer-scene-tests`.
Run both tests without opening a window or creating a device.

```powershell
ctest @tests -R '^origo-viewer-(scene-selection|program-integrity)$' --no-tests=error
if ($LASTEXITCODE) { throw "Viewer program checks failed ($LASTEXITCODE)" }
```

`origo-viewer-program-integrity` uses private copies of the generated containers
and their independent SHA-256 records. It flips the final byte of the resolve
program, exchanges programs at the original timestamp, removes a record and
checks failure before publication. A damaged launch copy or a leftover temporary
file must be replaceable using the original record.

The following build convention is for hosts in this repository. External
applications use public namespaced targets, their public headers and declared
tools and artifacts. They must not depend on internal deployment targets.

In this repository, depend on `origo_render-bytecode` before reading scene programs.
Use the `ORIGO_SHADER_GENERATED_DIRECTORY` and `ORIGO_SHADER_DIGEST_DIRECTORY`
properties of `origo::render` for the selected configuration. For each program
pair `SceneShaders/<name>.orsc` with `SceneShaders/<name>.sha256`. Pass the latter
file to `cmake/DeployShader.cmake` as `-DDIGEST=<path>` alongside `-DINPUT` and
`-DOUTPUT`. Only a successful compiler invocation may refresh a record. The record
contains 64 lowercase hex digits, stays in the build tree and requires no runtime
library. The program and digest directories must belong to the same build.

`origo-viewer-scene-selection` loads real deployed containers from private copies. It checks the enabled
backend profiles, stage names, binding strategies and Mesh output limits. It
removes, empties and swaps programs and verifies recovery after restoration.
It also checks adapter selection, lighting, zero capacity, unknown counts and
the six-program Direct deployment. Window builds cover option conflicts in
`origo-viewer-window-arguments` and parse offscreen shots in `origo-viewer-entry`.
In an engine build, `origo-viewer-offscreen-retry` uses a scripted backend to
check typed refusals for missing programs or disabled Mesh support, followed by
a Direct submission. These checks give no evidence of device execution or pixels.

The Detailed archive and fixed courtyard comparison require lit Direct records. The comparison accepts the
original producer-less records and rejects Mesh even for a zero-command clear.
For Mesh graph inspection use the [tagged command reader](#recorded-graph-commands).

### Command output

For a short check without a GPU, build `origo-viewer` and run the following.

```powershell
ctest @tests -R '^origo-viewer-command-output$'
```

The test redirects `--help` to writable and read-only handles. Write or final
flush errors go to stderr and return 1. Earlier errors and skips retain their
codes and diagnostics. Hub handles its own output. Window tests require exit 0
and a final `complete` event with status `passed`.

### Standalone application tests

Use the [Viewer top level](../README.md#standalone-application) with
`-DBUILD_TESTING=ON`. Build the default target to include the application tests.
Run from the same PowerShell session after a successful configuration.

```powershell
& {
    $ErrorActionPreference = 'Stop'
    $PSNativeCommandUseErrorActionPreference = $true
    cmake --build $build --config Develop
    ctest --test-dir $build -C Develop --output-on-failure --no-tests=error -E wheel-input
}
```

The command-output, scene-selection, program-integrity and shared checks also run
in an offscreen build.
`origo-viewer-shared` links only the shared application target. It verifies the nine
placements, centered Overview, reverse pose, orbit direction, both pitch limits,
pan at a different display height, zoom, redraw and reset without creating a device.
The engine's `origo-viewer-window-settlement` check also compares window input with
the resolved operations after skipped acquires and a rebuild. The engine's Viewer
test drivers use the engine selected at configure time for their Python imports.

Window builds add
argument checks. With in-process Capture they also test the evidence index and
live pipe. Run `ctest --test-dir $build -C Develop -R wheel-input --no-tests=error`
separately on an available interactive Windows desktop. Keep the engine build
for tests using RHI fixtures, Render test shaders and the measurement review tool.

Use the switches below in a fresh application build without enabling built-in
applications. The windowed application requests `graph_inspector` and, with
profiling, `profiler_panel` through `ORIGO_APP_COMPONENTS`. The latter includes
the graph inspector. Both require RenderGraph and a graphics backend. The panel
also requires profiling. The application selects these independently of engine
tests. Use `ORIGO_BUILD_VIEWER_WINDOW=OFF` and `ORIGO_RHI_WINDOW=NONE` for
a build without a window system.

Check each fresh installation against the selected build output. Expect
`origo-viewer.exe`, the nine scene, four detailed and five Mesh programs named by
`ORIGO_SCENE_PROGRAMS`, `ORIGO_DETAILED_PROGRAMS` and `ORIGO_SCENE_MESH_PROGRAMS`
under `shaders/SceneShaders/`,
and `shaders/DevtoolsOverlay/ImGui.orsc` only with a window. D3D12 adds
`D3D12/D3D12Core.dll` and the debug layer DLL when requested. Rebuilding
`origo-viewer` restores missing launch copies before a new installation.
Stop on configuration, build or installation failure. Use a new install prefix
for recovery so stale files cannot mask a missing dependency.

For [offscreen](rendering.md#first-world-offscreen-check), courtyard and measurement
drivers in a separate Viewer source tree, set `PYTHONPATH` to the absolute root of
the matching engine for the child process. Use a single directory and omit
`-E` and `-I` so Python reads it. The driver checks for its required files under
`tools/` there. A missing module is an error, even when another copy exists near
the Viewer. In the engine checkout, leave `PYTHONPATH` unset to use the local
tools. Deployed reader, comparison and replay bundles use their packaged modules.

Run from a clean directory. Check the three entry points before starting the
Viewer. Use a fresh evidence directory and the selected backend and adapter.

```powershell
& {
    $ErrorActionPreference = 'Stop'
    $PSNativeCommandUseErrorActionPreference = $true
    foreach ($driver in 'run_offscreen_check', 'run_courtyard_capture', 'run_measurement') {
        cmake -E env "PYTHONPATH=$engine" python -B -S "$source/tests/$driver.py" --help
    }
    cmake -E env "PYTHONPATH=$engine" python -B -S "$source/tests/run_offscreen_check.py" `
        --viewer $viewer --backend $backend --adapter $adapter --strict-validation --output $evidence
}
```

### Build variants

Use a separate `$build` directory for each set of CMake options. Rerun the
setup when switching builds so `$viewer`, `@tests` and `@device` stay in sync.

| Task | CMake options |
|---|---|
| Standard Windows checks | Both presets enable Viewer, its window, profiling and Capture IO. |
| In-process Capture, investigation and live queries | Add `-DORIGO_BUILD_CAPTURE=ON`. Keep Capture IO for frozen exports and report handoff. |
| No profiling | Set both `ORIGO_BUILD_PROFILING` and `ORIGO_ENABLE_PROFILING` to `OFF`. |
| No Capture | Set both `ORIGO_BUILD_CAPTURE` and `ORIGO_BUILD_CAPTURE_IO` to `OFF`. |
| Offscreen-only Viewer | Set `ORIGO_BUILD_VIEWER_WINDOW=OFF` and `ORIGO_BUILD_HUB=OFF`. |
| Independent archive readers | Follow the [CPU-only build](../../../src/devtools/capture/README.md#build-the-offline-tools). The guides use `$io` for its build directory. |

## Select a device

For manual GPU checks, continue in the same session. Choose a listed Vulkan UUID
or `luid:<16 hex digits>` from this boot. Repeat for each backend and adapter.

```powershell
$backend = "vulkan"  # or "d3d12"
& $viewer --backend $backend --list-adapters
if ($LASTEXITCODE) { throw "Adapter listing failed" }
$adapter = Read-Host "Adapter UUID or LUID"
if (!$adapter) { throw "Select an adapter" }
$device = @("--viewer", $viewer, "--backend", $backend, "--adapter", $adapter)
$out = "$build/viewer-$backend-$(Get-Date -Format yyyyMMdd-HHmmss-fff)"
New-Item -ItemType Directory -Path $out -ErrorAction Stop | Out-Null
```

Give each runner a fresh destination under `$out`. Window checks need an active
Windows desktop. Strict checks need Khronos synchronization validation for Vulkan
or the deployed Debug Layer for D3D12. Disable validation for timing runs.

Automatic selection may skip a test with exit 77. Record skips separately.
An explicitly selected device must pass [device acceptance](acceptance.md#device-acceptance)
to qualify. Keep the native logs, manifests and first difference.
