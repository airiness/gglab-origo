# App tests

Run PowerShell from the repository root. The [Develop setup](../../../TESTING.md#running-origo-checks)
defines `$build`, `$config` and `$tests`. The [standalone pacer](#frame-pacing)
uses its own build.

Request `ORIGO_APP_COMPONENTS=app_entry` with `BUILD_TESTING=ON` to run
`origo-app-entry`. It checks initial results and execution identities using
only the public App entry target.

## Frame pacing

`origo-app-pacing` passes explicit clock values to the scheduler without
sleeping or opening a window. Windowed Viewer builds include `origo::app_pacing`.
To test it alone without a GPU, use a fresh build directory.

```powershell
$pacing = "build/pacing"
cmake -S . -B $pacing -DBUILD_TESTING=ON -DORIGO_BUILD_APP_PACING=ON `
    -DORIGO_ENABLE_VULKAN=OFF -DORIGO_ENABLE_D3D12=OFF
cmake --build $pacing --config Debug --target origo-app-pacing-tests all_verify_interface_header_sets
ctest --test-dir $pacing -C Debug -R '^origo-app-pacing$' --no-tests=error --output-on-failure
```

For input, frame intervals and VSync, use [Viewer frame pacing](../../../apps/viewer/tests/frame-pacing.md).

## External application

The [consumer](consumer/CMakeLists.txt) is the top-level project. It adds the checkout once
and keeps Viewer, Hub and engine tests off. Use PowerShell 7 in an x64 MSVC developer shell
with CMake, Ninja and dumpbin on PATH. Use a fresh task directory and keep its run record
current per [AGENTS.md](../../../AGENTS.md). The copy needs no relative path to Origo.

```powershell
$engine = "$PWD"
$task = (New-Item -ItemType Directory "build/tmp/app-$(Get-Date -Format HHmmssfff)").FullName
@{owner = $env:USERNAME; purpose = 'External app checks'; status = 'active'
  lastUpdate = Get-Date -Format o} | ConvertTo-Json | Set-Content "$task/run.json"
Copy-Item -Recurse src/app/tests/consumer "$task/client"
& "$task/client/run.ps1" -Engine $engine -Output "$task/matrix"
$code = $LASTEXITCODE
Import-Csv "$task/matrix/results.csv" | Format-Table
if ($code) { throw 'Inspect the failed requests in the matrix' }
```

The runner uses Release. It continues after a failed request and returns nonzero if any
request failed. A missing provider stops that configuration before compilation. Fixes should
let the same request reach its executable. Use `-Requests app_pacing,app` for a subset.
`-InitialCache` accepts a CMake initialization file for local dependency sources.

| Request | Selected capabilities and minimum check |
|---|---|
| `platform` | Windows without a backend or UI. Link a window event consumer and check ordered key transitions without creating a window. |
| `imgui_input`, `app_input`, `mixed_input` | Windows without a backend. Forward input into a standalone ImGui context using the current name, the compatibility name or both. |
| `app_pacing` | No backend. Check fixed 50 Hz plans, retry, maintenance and an invalid rate. |
| `app` | Windows and Vulkan. Request `origo::app` and verify its pacing, platform and RHI links without opening a window. |
| `window_submission` | Vulkan and RenderGraph. Link `origo::window_submission`, resolve Acquire, Submit and Settle, and compile a clear graph. See [window graph submission](#window-graph-submission). |
| `app_entry` | Check Run and ExecutionRun separately and issue distinct run IDs. |
| `profiling`, `graph_profile`, `measurement_report` | Enable the recorder. Register a definition, map graph timing (Vulkan and RenderGraph) or check the CPU report mode. |
| `capture`, `capture_io` | Bind a matching output after rejecting a stale color, or publish and read a new snapshot with IO alone. |
| `graph_capture`, `profile_projection` | Associate graph identity with Capture (Vulkan and RenderGraph), or resolve projection with both CPU runtimes. |
| `render`, `rendergraph` | No backend. Reject a stale material, or compile a clear and reject an undefined read. |
| `render_session` | Vulkan, RenderGraph, Render and native shaderc (or `ORIGO_SHADERC_EXECUTABLE`). Resolve `SceneSession::Create` and read three metadata containers from this build's declared deployment. Check nonempty SPIR-V 1.6 compute entries and VulkanMutableV1. No device or GPU submission. |

To isolate one request, use the same client directly. Stop on the first failing command.

```powershell
$case = "app_pacing"
$b = "$task/single/$case"
cmake -S "$task/client" -B "$b/build" -G Ninja -DCMAKE_BUILD_TYPE=Release `
    "-DORIGO_SOURCE_DIR=$engine" "-DREQUEST=$case"
if ($LASTEXITCODE) { throw 'Configuration failed' }
cmake --build "$b/build" --target consumer --verbose
if ($LASTEXITCODE) { throw 'Build failed' }
cmake --install "$b/build" --prefix "$b/run"
if ($LASTEXITCODE) { throw 'Deployment failed' }
Push-Location "$b/run"
try { & ./consumer.exe; if ($LASTEXITCODE) { throw 'Consumer failed' } }
finally { Pop-Location }
```

For a header ownership negative control, configure `app_pacing` in a new directory with
`-DEXTRA_HEADER=app/Run.h`. Require a diagnostic naming that header and the provider's
`FILE_SET HEADERS`. A shared include directory alone cannot establish ownership.
For an App request missing its target, compare a new configuration with
`-DORIGO_BUILD_APP_PACING=ON` to distinguish module inclusion from target creation.
For `profile_projection` add `-DORIGO_BUILD_RENDERGRAPH=ON` to include graph execution.
For `graph_capture` add `-DORIGO_BUILD_SHADERC=ON` to test tool availability independently.

Each matrix directory records commands and stage logs. Inspect `build/dependencies.txt`
for effective options, added directories, fetched packages, public headers and link
interfaces. Compare `build/includes-Release.txt`, `build.log`, `link.txt`, `imports.log`
and `deployment.csv` for generated includes, actual compiler and linker inputs, DLL imports
and installed bytes. The runner starts the installed EXE in its own directory with only
Windows system directories on PATH. Use a fresh directory for every run, including snapshot IO.

## Standalone Win32 window

Set `ORIGO_APP_COMPONENTS` to `app` before the single `add_subdirectory` call. Enable
`ORIGO_RHI_WINDOW=WIN32` and at least one RHI backend. Link `origo::app` for Window,
events, platform, RHI and pacing. The window owns no device or output graph. A host
can select `app;window_submission` and enable `ORIGO_BUILD_RENDERGRAPH` for graph
output. The built-in windowed Viewer selects both components and adds its UI.

The [external host](consumer/WindowHost.cpp) creates a hidden window and uses
`Window::CreateSurface` for adapter selection, device creation and FIFO presentation.
`window_graph` clears through the graph. `window_rhi` records the same colors directly
without building RenderGraph. `window_ui` draws an interactive marker and text on the
graph output. All three use the copied client, `$engine` and `$task` from
[External application](#external-application). Use an unlocked, unobstructed Windows
desktop and the same adapter LUID for both backends. Install the validation layers
described in [RHI verification](../../rhi/tests/README.md#validation-evidence).
Run the entire block in the developer shell. Each attempt installs into a fresh directory.

```powershell
& {
    $ErrorActionPreference = 'Stop'
    $adapter = Read-Host 'luid: followed by sixteen hex digits'
    foreach ($backend in 'vulkan','d3d12') {
        foreach ($mode in 'graph','rhi','ui') {
            $b = "$task/window-$backend-$mode"
            $run = (New-Item -ItemType Directory "$b/$(Get-Date -Format yyyyMMdd-HHmmss-fff)").FullName
            $options = @("-DORIGO_SOURCE_DIR=$engine", "-DBACKEND=$backend", "-DREQUEST=window_$mode",
                "-DCMAKE_USER_MAKE_RULES_OVERRIDE_CXX=$engine/cmake/Develop.cmake")
            if ($backend -eq 'd3d12') { $options += '-DORIGO_DEPLOY_D3D12_DEBUG_LAYER=ON' }
            cmake -S "$task/client" -B "$b/build" -G Ninja -DCMAKE_BUILD_TYPE=Develop @options
            if ($LASTEXITCODE) { throw 'Configuration failed' }
            cmake --build "$b/build" --target consumer --verbose *> "$run/build.log"
            if ($LASTEXITCODE) { throw "Build failed. See $run/build.log" }
            cmake --install "$b/build" --prefix "$run/install"
            if ($LASTEXITCODE) { throw 'Installation failed' }
            dumpbin /dependents "$run/install/consumer.exe" > "$run/imports.log"
            if ($LASTEXITCODE) { throw 'Import check failed' }
            python -B "$engine/src/app/tests/graphs/run_window.py" "$run/install/consumer.exe" `
                --backend $backend --path $mode --adapter $adapter --output "$run/check"
            if ($LASTEXITCODE) { throw "Window check failed. See $run/check" }
        }
    }
}
```

Check the link line and `dependencies.txt`. All three omit Viewer, Hub and test libraries.
Only the graph and UI cases link the submission and graph libraries. Only the UI case
links ImGui and installs a shader. Each installation includes the executable and, for
D3D12, the two Agility DLLs under `D3D12/`. The [driver](graphs/run_window.py) lives in the checkout and
starts the installed executable from an empty working directory with a system-only PATH.

Inspect `result.json` and `window.log`. At each step the driver checks six visible pixels
against exact blue or red. Enter changes the color. Two resizes and a minimize/restore
exercise four generations. The two graph paths first return an unused image. Escape then
submits a last clear and waits for the close event before Present. Check the pending
GPU sample separately from the outstanding presentation, final completion and retirement.
Use the controlled Viewer and Hub checks for deterministic rejection and retry.
For negative controls, repeat the app configuration with `-DORIGO_RHI_WINDOW=NONE`
or `-DEXTRA_HEADER=app/WindowSubmission.h`. Both must fail.

### Windows events and optional ImGui input

Before the one `add_subdirectory`, select `ORIGO_APP_COMPONENTS=platform` for
`origo::platform` alone. With both backends off, this works even with
`ORIGO_RHI_WINDOW=NONE`. Include `origo/platform/Win32Window.h` and handle
the ordered `WindowEvent` span from `PumpEvents()` before the next pump.
Process observed transitions in order, including a press and release in one
batch after focus returns. A redraw or submission retry consumes no input.
The host owns its bindings and focus policy.

The default [platform check](consumer/Platform.cpp) uses event values.
On an available Windows desktop, run that installed `consumer.exe --window`
separately to post focus changes, an Enter press, repeat and release to its
own hidden window. This exercises the OS queue without a graphics device.

For UI event forwarding, request `imgui_input` and link `origo::imgui_input`.
The old `app_input` request and `origo::app_input` still select this UI adapter.
Both names keep `origo/app/ImGuiInput.h` and `origo::app::FeedImGuiInput`.
Pass each event once. The aliases share a single library even if both appear
on the link line. The [adapter check](consumer/InputAdapter.cpp) tests keys,
text, wheel axes, pointer capture loss and focus loss without a renderer.
No shader compiler, shader, external font or window is required.

Use fresh output directories for these independent checks. With an unavailable
ImGui source override only the platform case should succeed. Repeat the UI
cases with the pinned source available. Check `dependencies.txt`, the verbose
compile and link commands and the installed files for each consumer. An unrelated
UI target in the same build must not add ImGui to a platform-only executable.

### Window UI deployment

For the UI case request `app_imgui;window_submission` with RenderGraph, a window
backend and either `ORIGO_BUILD_SHADERC=ON` or a compatible `ORIGO_SHADERC_EXECUTABLE`.
The example also names `app` and `imgui_input` explicitly. `app_imgui`
includes the window, input adapter and renderer.
The standalone host uses the default font embedded in ImGui. It uploads the atlas
once, then keeps each draw's buffer lease through submission or confirmed cancellation.

See the [consumer](consumer/CMakeLists.txt) for the complete top-level project.
Call `origo_deploy_imgui(consumer)` once for the executable. Use a separate runtime
directory per independent launcher and configuration. Build the executable before
installing. The helper prepares the target's `ORIGO_IMGUI_PROGRAM` path (declared by
`origo::imgui_renderer`) relative to the executable and generates a private
`ImGuiProgram.h` with the path, profiles and SHA-256. Install the program at that
relative path. Call `origo_deploy_agility_sdk(consumer)` separately for D3D12.
[WindowOverlay.h](consumer/WindowOverlay.h) reads only the executable's copy.
The renderer checks both stages against the device. The host checks the exact
deployed bytes before uploading the atlas. Inspect the three marker samples for
green before Enter and yellow after it. Separately from the six clear samples,
the driver checks the ordered text grid on the opaque black panel. Each point
must show black or a bright white glyph from the default bitmap font. At least
one row must have a black gap between strokes. Require 10 to 135 bright samples
out of 273, with equal RGB channels above 200. The exact count may vary.

For deployment checks, repeat the block with Ninja Multi-Config, set
`-DCMAKE_CONFIGURATION_TYPES=Develop;Release` as one argument and pass matching
`--config` arguments to build and install. Switch back to Develop, rebuild without
changes and check that the EXE and program timestamps stay fixed. Move the launch
copy of the program out of `bin/ui/Develop` and rebuild to restore it. Reconfigure
with `-DREQUEST=window_graph` and use a fresh install. The active directory switches
to `bin/Develop` and contains no UI program. Never reuse an install after a failed
configure, compile or copy.

In separate copies of a good UI install, remove the program, substitute the other
backend's single-profile file or substitute a different build's valid same-profile
file with a different digest. Run the EXE directly with the adapter argument from
a separate directory. Expect a nonzero exit before font upload or window output
and a diagnostic identifying the missing file, stage or stale container. Restore
the original file and run the full desktop check again.

## Window graph submission

Enable `ORIGO_BUILD_RENDERGRAPH` and an RHI backend. Add `window_submission` to
`ORIGO_APP_COMPONENTS` before adding Origo and link `origo::window_submission`.
The host supplies the device and swapchain. It can use [a clear pass](consumer/WindowClear.h)
without a UI, scene, shader compiler or observation service.

Run the external matrix with `-Requests window_submission`. With `ORIGO_RHI_WINDOW=NONE`
in the initial cache this still checks the header, real link inputs and a compiled present
export. The client never opens a window. In fresh directories, configure the same request
with `-DOUTPUT_PROVIDER=app_imgui` to reproduce the missing provider or
`-DEXTRA_HEADER=app/ImGuiSession.h` to reject a header owned by another component.

After a successful acquisition, call `Submit` or return the image through `Settle`.
Keep recording inputs alive while `HasPendingBatch()` holds, including after a throw.
Continue settling while `IsPending()` holds. A returned image may need a Present retry
after cancellation. Only a submitted frame can report a presentation status. Track the
submission point independently and retire storage after its last use completes on every
queue. Quarantine indeterminate work on device failure.

For execution on Windows, use a top-level engine build with testing enabled,
`ORIGO_RHI_WINDOW=WIN32` and the same component and backend options. The
`origo-window-submission-tests` target uses the RHI test window. Run
`ctest @tests -R '^origo-window-submission-(vulkan|d3d12)$' --no-tests=error -V`
on a desktop. Check for both raw and recorded cancellation, then completed blue and
red submissions. A skip gives no device evidence. Use the composition checks below
for pixel readback and the Viewer and Hub tests for injected retry sequences.

## Standalone offscreen applications

Use `ORIGO_APP_COMPONENTS` before the single `add_subdirectory` call. List target names
without `origo::`, then link the selected public targets. Repeating a name or enabling
a built-in user of the same component shares the target.

| Component | Required options |
|---|---|
| `app_entry` | None |
| `graph_profile` | RenderGraph, an RHI backend and profiling |
| `measurement_report` | Profiling |
| `graph_capture` | RenderGraph, an RHI backend and `ORIGO_BUILD_CAPTURE` |
| `profile_projection` | Profiling and `ORIGO_BUILD_CAPTURE`. The History and EvidenceIndex bridge also works without a GPU. |

Profiling here requires `ORIGO_BUILD_PROFILING` and `ORIGO_ENABLE_PROFILING`.
The latter defaults to the former on a fresh build. Missing requirements fail at configure
time. `ORIGO_BUILD_CAPTURE_IO` remains separate. See [the consumer project](consumer/CMakeLists.txt)
for the four combinations. With both options off the host passes no execution observations.

For a direct raster session, enable `ORIGO_BUILD_RENDER`, `ORIGO_BUILD_RENDERGRAPH`,
a matching backend and a shader compiler. Link `origo::render_session` and call
`origo_deploy_scene_raster(my_exe)` on the launch target. Use a dedicated output directory
per configuration. The function supplies the generated `<SceneRasterPrograms.h>`
manifest and copies the six containers beside the executable under `SceneShaders/`.
`origo::render_session` lists them in `ORIGO_SCENE_RASTER_PROGRAMS` in
`SceneShaderArtifacts` order. The [host](consumer/Offscreen.cpp) checks each file against
its compiled digest and device strategy before handing the bytes to the session for
exact program, layout, variant and stage checks. The Render build still compiles its
complete manifest. This deployment omits Work and UI. For D3D12 call
[`origo_deploy_agility_sdk(my_exe)`](../../../tools/d3d12/README.md) as well.

### Device checks

Use the copied client, `$engine` and `$task` from [External application](#external-application)
in an x64 MSVC developer shell. The device cases take an explicit
[adapter](../../rhi/tests/README.md#select-an-adapter). Use the LUID of the same single-node
adapter for both backends. This example uses the native compiler. To reuse a compatible
host tool, add `"-DORIGO_SHADERC_EXECUTABLE=$shaderc"` to the scene configuration.
Each attempt keeps fresh logs and run directories alongside the reusable build and
installation. Run the whole block so a failure stops the sequence before the next step.

```powershell
& {
    $ErrorActionPreference = 'Stop'
    $adapter = Read-Host 'luid: followed by sixteen hex digits'
    foreach ($backend in 'vulkan','d3d12') {
        foreach ($mode in 'graph','none','measure','capture','both') {
            $b = "$task/$backend-$mode"
            $logs = (New-Item -ItemType Directory "$b/$(Get-Date -Format yyyyMMdd-HHmmss-fff)").FullName
            $argsList = @("-DBACKEND=$backend", "-DORIGO_SOURCE_DIR=$engine")
            if ($backend -eq 'd3d12') { $argsList += '-DORIGO_DEPLOY_D3D12_DEBUG_LAYER=ON' }
            if ($mode -eq 'graph') {
                $argsList += '-DREQUEST=graph_execution'
            } else {
                $argsList += @('-DREQUEST=offscreen', "-DMEASURE=$($mode -in 'measure','both')",
                               "-DCAPTURE=$($mode -in 'capture','both')")
            }
            cmake -S "$task/client" -B "$b/build" -G Ninja -DCMAKE_BUILD_TYPE=Release @argsList
            if ($LASTEXITCODE) { throw 'Configuration failed' }
            cmake --build "$b/build" --target consumer --verbose *> "$logs/build.log"
            if ($LASTEXITCODE) { throw "Build failed. See $logs/build.log" }
            cmake --install "$b/build" --prefix "$b/deploy"
            if ($LASTEXITCODE) { throw 'Installation failed' }
            dumpbin /dependents "$b/deploy/consumer.exe" > "$logs/imports.log"
            if ($LASTEXITCODE) { throw "Import check failed. See $logs/imports.log" }
            foreach ($run in 'normal','pressure') {
                $flags = @()
                if ($run -eq 'pressure') {
                    if ($mode -in 'graph','none') { continue }
                    $flags += '--pressure'
                }
                $cwd = New-Item -ItemType Directory "$logs/$run"
                $previous = $PWD.Path
                try {
                    Set-Location -LiteralPath $cwd.FullName
                    & "$b/deploy/consumer.exe" $adapter @flags *> native.log
                    if ($LASTEXITCODE) { throw "Consumer failed. See $cwd/native.log" }
                } finally {
                    Set-Location -LiteralPath $previous
                }
            }
        }
    }
}
```

For device acceptance also apply [native validation](../../rhi/tests/README.md#validation-evidence).
Compare `dependencies.txt`, `includes-Release.txt`, the executable link command and imports.
No test library, window host, UI, archive reader or Viewer belongs to these applications.

- `graph_execution` requires only graph execution and RHI. It cancels a recorded batch
  before submission, checks the untouched texture, retries a clear and load/store pair,
  then reads the exported blue texture on the next submission. State advances from 0
  to 1 to 2. Content stays at 1 across the read. Use `rendergraph` for the no-backend
  compiler check including an undefined read.
- `offscreen` submits a square and composites its color into the host texture.
  The business copy in the output graph always writes a tightly packed 64×64
  `output.rgba` with opaque red in [16, 48) on both axes and opaque blue elsewhere.
  Both graphics points must complete. Compare the full files across modes and backends.
- Measurement writes `measurement.json` with one host scope and both GPU intervals.
  Capture checks a separate pixel copy and indexes both submissions. Only the combined
  case links the profile and delivers decoded timings to Capture. Under `--pressure`
  the one timing page remains assigned to the scene and the capture copy has no slot.
  Expect a valid partial measurement or a rejected copy for each selected observer.
  The test returns zero only if the expected verdict and business output agree.
- Rebuild without edits. Then remove `Geometry.orsc` from the installed copy or replace
  it with the other backend's file. Expect exit 1 before publication. Reinstall to a
  fresh directory and repeat the positive case. To verify repair without relinking,
  remove the build output copy from `bin/Release/SceneShaders` and rebuild `consumer`.

## Independent graphs

For a standalone build, enable `BUILD_TESTING` and `ORIGO_BUILD_RENDERGRAPH`
with a matching backend and shader profile. Set `ORIGO_BUILD_SHADERC=ON` or
supply `ORIGO_SHADERC_EXECUTABLE`. Leave Viewer, Hub and RenderScene disabled.
The independent graph runs without ImGui or profiling.

```powershell
cmake --build $build --config $config --target origo-independent-graph-tests
ctest @tests -R '^origo-independent-graph(-vulkan|-d3d12)?$'
```

The GPU test submits Quadrants and its offscreen Composite, then Clear without
an output. Neither operation has a scene. Match the output to the original
color revision and submission. Clear must advance only the producer.

The graph and [composition](#imgui-composition) tests share two kinds of checks.

| Case | Coverage |
|---|---|
| Unsuffixed Core | Controlled device, requires the `spirv_1_6` profile regardless of host backend |
| `-vulkan` or `-d3d12` | Extended GPU submissions and RGBA8 readback |

Use `ctest @tests -N -V -R '^origo-(independent-graph|devtools-composition)'`
to find the deployed shader paths and commands. For device qualification,
append `--adapter` with a Vulkan UUID or `luid:` plus 16 hex digits to the
native backend or Python window command. Verify the adapter and native validation
logs. A LUID request can produce a UUID in the log. Match both to the same
[adapter listing](../../rhi/tests/README.md#select-an-adapter). Only automatic
selection may skip with exit 77.

## ImGui composition

The controlled test checks clipping and draw data lifetime across a rejected
submission. Builds with the ImGui renderer include these tests. For a standalone
graph build, add `-DORIGO_BUILD_COMPOSITION_TESTS=ON`.

```powershell
cmake --build $build --config $config --target origo-devtools-composition-tests
ctest @tests -R '^origo-devtools-composition'
python -B -m unittest discover -s src/app/tests/graphs
```

On Windows the `-window-` cases use a private desktop. To check visible pixels,
append `--desktop-pixels` to the [Python window command](graphs/run_composition.py)
listed by CTest. Keep the desktop unlocked and unobstructed. The runner raises
the window and checks the four corners and Inspector text across resize, restore
and hiding the Inspector.

## Capture integration

With `ORIGO_BUILD_CAPTURE=ON`, compare [submission evidence](../../devtools/capture/investigation.md#in-process-submission-evidence)
to queue receipts. Reject a point from another queue with the same numeric value.
The [live index](../../devtools/capture/investigation.md#live-evidence-index) must
retain both operations as timings arrive. Enable `ORIGO_BUILD_PROFILING` and
`ORIGO_ENABLE_PROFILING` together to check that History links each graph to its
workload and consumes later changes without a second delivery.

Add `ORIGO_BUILD_CAPTURE_IO=ON` and run `ctest @tests -R '^origo-independent-graph-snapshots-'`.
The test holds Quadrants while both timings are pending. For Clear, it checks
the first pass and graph intervals even with profiling off. Only settled
snapshots from a profiled producer include History summaries.

To keep a sample on Windows, build the [offline readers](../../devtools/capture/README.md#build-the-offline-tools)
in `$io`. Use the last argument of the snapshot command listed by `ctest @tests -N -V`
for `$profiled` (`1` with History, `0` without).

```powershell
$backend = "vulkan"  # or "d3d12"
$adapter = Read-Host "Vulkan UUID or luid: followed by 16 hex digits"
if (!$adapter) { throw "Choose an adapter" }
$profiled = Read-Host "History enabled for this producer (0 or 1)"
if ($profiled -notin "0", "1") { throw "Enter 0 or 1" }
$shader = "$build/src/app/tests/graphs/shaders/$config/GraphChecks/Composite.orsc"
$sample = "$build/graph-$backend-$(Get-Date -Format yyyyMMdd-HHmmss-fff)"
New-Item -ItemType Directory -Path "$sample/exports" -ErrorAction Stop | Out-Null
& "$build/$config/origo-independent-graph-tests.exe" $shader --snapshots "$sample/exports" `
    --backend $backend --adapter $adapter > "$sample/native.log" 2>&1
if ($LASTEXITCODE) { throw "Independent graph failed" }
python -I -B -S src/devtools/capture/tests/check_snapshot.py "$io/Release/origo-capture.exe" `
    "$io/capture-reader.pyz" $sample --recorded-graph $profiled
```

Keep `native.log` with `exports/`. See [frozen execution checks](../../devtools/capture/tests/README.md#frozen-executions)
for relocation, receipt matching and invalid packages.
