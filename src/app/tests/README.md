# App tests

Run PowerShell from the repository root. The [Develop setup](../../../TESTING.md#running-origo-checks)
defines `$build`, `$config` and `$tests`. The [standalone pacer](#frame-pacing)
uses its own build.

Windowed Viewer builds also register `origo-app-entry`. Run
`ctest @tests -R '^origo-app-entry$'` to check that the window-only entry rejects
non-window requests and command-line help still works after each rejection.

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
| `app_pacing` | No backend. Check fixed 50 Hz plans, retry, maintenance and an invalid rate. |
| `app` | Windows, Vulkan and pacing. Resolve the window API without showing a window. |
| `window_submission` | Vulkan and RenderGraph. Check the current header owner `origo::app_imgui` and resolve acquisition. Set `-DOUTPUT_PROVIDER=<name>` without the namespace when ownership changes. UI links fail the dependency check. |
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
