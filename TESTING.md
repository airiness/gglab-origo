# Running Origo checks

Run from the repository root. For example, in PowerShell:

```powershell
$build = "build/windows-vs2026-x64"
$config = "Develop"
cmake --preset windows-vs2026-x64 -B $build -DBUILD_TESTING=ON -DORIGO_DEPLOY_D3D12_DEBUG_LAYER=ON
cmake --build $build --config $config
$tests = @("--test-dir", $build, "-C", $config, "--output-on-failure", "--no-tests=error")
```

Use your actual build directory and configuration. The build selects the backends, shader
profiles and optional modules. Debug and Develop also exercise checks omitted in Release.
Build all targets before running the full suite.

## Core

Run the affected contracts, regressions and short device paths during development.
Choose one command. Add `-N` to inspect the selection without running it.

```powershell
ctest @tests -L '^core$'
ctest @tests -L '^core$' -R '^origo-rhi-'
ctest @tests -L '^core$' -L '^viewer$'
```

Core includes scripted failure cases, the small Bindless probe and dual-stage sampling,
two-frame clear and triangle readback, Viewer publication and world checks, and the reduced
courtyard captures.
It can use real GPUs. `gpu` only labels some device tests; excluding it does not select a
CPU-only suite.

## Extended

Run the relevant checks when changing a module, toolchain or platform and before
merging. Extended adds native queue and swapchain scenarios, descriptor and geometry
capacity cases, shader compiler and rejection checks, and GPU synchronization tests.
Use a Windows desktop session for swapchains. Choose the full group or filter by name:

```powershell
ctest @tests -L '^extended$'
ctest @tests -L '^extended$' -R 'bindless|shader'
```

Each top-level Origo test has **one** scope label, `core` or `extended`, alongside any
existing labels. Set it at registration. Extended runs only the additional cases. To run
both once, omit the scope filter (`ctest @tests`), optionally keeping `-R` or a module
label. An empty selection is an error. A test with skip code 77 can still yield a successful
CTest exit; record skips separately.

Also run the affected checks outside CTest:

| Change | Checks |
|---|---|
| C++ or module boundaries | `python tools/check_format.py`, `python tools/check_module_boundaries.py` |
| Frame scheduling and event timeouts | [Frame pacing](#frame-pacing) |
| Python checks and runners | Run `python -B -m unittest discover -s <directory>` separately for `tools/tests`, `src/rhi/tests` and `src/app/tests/graphs`. Check the number discovered in each directory. |
| Dependencies, options or public headers | [Consumer builds](.github/workflows/consumer-builds.yml), including `python tools/check_reader_only.py` on Linux; check the affected backend and feature combinations |
| Bindings, queues or presentation | [RHI validation and traces](src/rhi/tests/README.md#validation-evidence) |
| Adapter selection, clear capture or archived NPY files | [RHI clear and offline recipe checks](src/rhi/tests/README.md#offscreen-recipes), including strict validation on each available backend |
| DrawTriangle, shader deployment or graph timestamps | [Manual and RenderGraph triangle checks](src/rhi/tests/README.md#drawtriangle-and-graph-timing), including a graph-disabled build and the four timing modes with CPU instrumentation disabled |
| Independent submissions, delayed GPU timings or Inspector composition | [Independent graph and composition](#independent-graph-and-composition), including the no-UI build and the private desktop checks |
| Window pacing or event waits | [Quiet and moving pointer intervals](apps/viewer/README.md#window-frame-pacing), [measurement start under early input (`--profiler-start`)](apps/viewer/README.md#measure-a-window) and [Profiler layout cost](apps/viewer/README.md#profiler-display-comparison-and-report-review) on both backends |
| Profiler selection, measurement or archived reports | [Standalone reader](apps/viewer/README.md#measuring-a-fixed-set-of-submissions), [Viewer `--profiler-graphs` and `--profiler-measure`](apps/viewer/README.md#interactive-profiler), and [Hub re-entry](apps/hub/README.md#verification) |
| Window resizing, image return, graph cancellation or shutdown deadlines | [Win32 lifecycle and settlement](src/rhi/tests/README.md#win32-lifecycle-and-settlement), including the Viewer cancellation timeout when the shutdown policy changes |
| Desktop input, presentation or deployment | [RHI windows](src/rhi/tests/README.md#win32-lifecycle-and-settlement), [Viewer](apps/viewer/README.md#verification), [Hub handoff and console](apps/hub/README.md#verification) |
| Courtyard, work delivery, drawing or capture | [Full three-shot matrix for the affected modes](apps/viewer/README.md#offscreen-courtyard-regression) |

## Frame pacing

Windowed Viewer builds include `origo::app_pacing`. To exercise the scheduler
on its own, use a fresh directory with both backends disabled. The tests pass
explicit clock values and never open a window or sleep.

```powershell
cmake -S . -B build/pacing -DBUILD_TESTING=ON -DORIGO_BUILD_APP_PACING=ON `
    -DORIGO_ENABLE_VULKAN=OFF -DORIGO_ENABLE_D3D12=OFF
cmake --build build/pacing --config Debug --target origo-app-pacing-tests all_verify_interface_header_sets
ctest --test-dir build/pacing -C Debug -R '^origo-app-pacing$' --no-tests=error --output-on-failure
```

### FIFO window baseline and Immediate presentation

On both backends, use the [Viewer pacing check](apps/viewer/README.md#window-frame-pacing)
with a selected adapter and a fresh output directory. Keep the default, explicit `60` and
`uncapped` FIFO runs together. For each explicit limit repeat with `--vsync off` on a
supported adapter. Check the request and the actual mode on every generation. A diagnosed
lack of support is not a successful Immediate run. Record the revision, build, driver and
desktop refresh rate. Compare host intervals, slot checks and event waits, not inferred
display FPS. Use the [RHI swapchain checks](src/rhi/tests/README.md#swapchain-checks) for
native parameters and retirement, separate from the pacing runs.

Separately run the [Hub profiler handoff](apps/hub/README.md#verification) with `--cross-backend`
and the [continuous measurement check](apps/viewer/README.md#measure-a-window) with
`--strict-validation --frames 300 --limits` **without** `--window`. Keep the handoff receipts,
reports and native logs. Offscreen results have no window pacing or presentation mode.

The Core test `origo-viewer-measurement-reports` also checks an unmodified, single-member
Viewer export. To verify it without a build, GPU or window:

```powershell
python -I -S apps/viewer/tests/run_measurement.py --report apps/viewer/tests/viewer-window-fifo-v3.json
```

The archived window was uncapped with FIFO presentation. Expect `vsyncRequested=unknown`
and `presentMode=fifo`. For fresh exports use `run_window_check.py --profiler-measure`
with the selected `--vsync` setting. It checks the saved conditions against the launch
and the generation at measurement start, including exports after a resize.

## Replacing Sandbox commands

Sandbox has been removed. Start with a fresh build and deployment so old
executables and shaders cannot mask missing dependencies. Build the named
tests with `BUILD_TESTING=ON`. Use
`--backend vulkan` or `--backend d3d12` and, where applicable, `--adapter <UUID>`
or `--adapter luid:<16 hex digits>` on the same boot. Paths below are relative to
the runtime directory for executables and the repository root for Python.

| Old `origo-sandbox` argument or workflow | Replacement |
|---|---|
| `--help`, `-h` | Use `origo-viewer --help`, `origo-hub --help` or `python <runner> --help`. There is no combined list of modes. |
| `--list-adapters` | `origo-rhi-readback-tests --backend d3d12 --list-adapters` for basic capabilities and [SDK paths](tools/d3d12/README.md). Viewer checks scene requirements instead. |
| `--capture-clears` and eight channels | Same arguments on `origo-rhi-readback-tests`. For NPY files use [run_clear_recipe.py](src/rhi/tests/README.md#offscreen-recipes) with `--exe` instead of `--sandbox`. Use `--verify` on saved directories, including old manifests. |
| `--capture-triangle --execution manual` or `graph` | `origo-rhi-triangle-tests --backend vulkan` or `origo-rendergraph-triangle-tests --backend vulkan`. The executable selects the path. Use [run_triangle.py](src/rhi/tests/README.md#drawtriangle-and-graph-timing) with `--manual` and `--graph` for comparison, `--deployment --clear <readback-exe>` for missing or invalid packages. |
| `--gpu-timing graph`, `draw` or `all` | Same option on the graph executable only. Omit it for no markers. `run_triangle.py --graph <exe> --timing` checks all four modes. |
| Default clear, `--draw-triangle`, `--background` | `origo-rhi-swapchain-tests` or `origo-rhi-triangle-tests` with `--window` **first**, then `--backend`. Clear switches on restore, not a timer. [run_window_checks.py](src/rhi/tests/README.md#win32-lifecycle-and-settlement) uses a private desktop by default; use `--test-program`, not `--sandbox`. |
| `--graph-overlay`, Inspector, menu switching | No case selector. Run [independent graph and composition](#independent-graph-and-composition) for submission, orientation and overlay checks. |
| `--profile-diagnostics`, menu measurements | No menu events. Use [Viewer profiler checks](apps/viewer/README.md#interactive-profiler) and [Hub re-entry](apps/hub/README.md#verification). Read old reports with `python -B apps/viewer/tests/run_measurement.py --report <file.json>`. |
| `open-vs.bat sandbox`, Hub Clear, Triangle or Menu | The workspace name returns 2. Use `open-vs.bat all` for Hub and the checks under `Tests/RHI` and `Tests/RenderGraph`, or `open-vs.bat viewer` for scenes. [Old settings](apps/hub/README.md#launch-settings) are not silently remapped. |

The old application returned **0** for success, **1** for execution failure and
**2** for invalid arguments. RHI capture programs and recipe runners keep that
distinction. **77** means skipped, not passed: a native Auto selection can lack
a suitable device; the capture runners allow this skip only with `--ctest`.
An explicit device failure is not a skip. Hub and Viewer use **1** for errors
including invalid arguments, and standalone Hub console cancellation returns
**130**. The offline measurement reader returns **0** for verified success.
A verified partial report returns **1** with its member count and stop reason;
invalid data returns **1** with a diagnostic instead of a verified summary.

## Shader toolchain and compute readback

The offline check opens both deployed containers using the generated IDs and layout
signatures. It needs a native Windows x64 compiler toolchain and no graphics device.
For a clean CPU-only build, use a separate directory with explicit profiles.

```powershell
$offline = "build/shader-toolchain"
cmake -S . -B $offline -G "Visual Studio 18 2026" -A x64 `
    -DBUILD_TESTING=ON -DORIGO_BUILD_SHADERC=ON `
    -DORIGO_ENABLE_VULKAN=OFF -DORIGO_ENABLE_D3D12=OFF `
    "-DORIGO_SHADER_PROFILES=spirv_1_6;sm_6_6"
cmake --build $offline --config Debug --target origo-shader-toolchain-tests
ctest --test-dir $offline -C Debug -R '^origo-shader-toolchain$' --no-tests=error --output-on-failure
ctest --test-dir $offline -C Debug -R '^origo-shader-(shared-layout|spirv-debug-info)$' --no-tests=error --output-on-failure
python -B src/shader/tests/verify_incremental_recovery.py $offline --configuration Debug
```

For archived files, pass full paths to `WriteBuffer.orsc` and `DrawTriangle.orsc` in
that order to `origo-shader-toolchain-tests`. Both must provide the built profiles.
The recovery script temporarily removes generated files. Use an isolated VS build.
External projects under `src/shader/tests/consumer` exercise the public shader
function with default or custom deployment, and standalone reader, math and RHI builds.

For Windows GPU checks, enable a matching backend and profile plus Math (provided by
RenderScene or enabled with `ORIGO_BUILD_MATH=ON`). Build `origo-write-buffer-readback`
and run `ctest @tests -R '^origo-shader-write-buffer-'`. RenderGraph adds graph cases.
The [triangle programs](src/rhi/tests/README.md#drawtriangle-and-graph-timing) use
their own shader target and do not require Math. An external host compiler can be
selected with `ORIGO_SHADERC_EXECUTABLE` instead of building the compiler in-tree.

## Independent graph and composition

For a standalone build, enable `BUILD_TESTING`, `ORIGO_BUILD_RENDERGRAPH` and a matching
backend and shader profile. Build `ORIGO_BUILD_SHADERC` or supply `ORIGO_SHADERC_EXECUTABLE`.
Leave the applications and RenderScene disabled. The independent test needs
neither ImGui nor CPU instrumentation. Enable `ORIGO_BUILD_PROFILING` and
`ORIGO_ENABLE_PROFILING` together to also check History delivery. In a separate build, set
`ORIGO_BUILD_COMPOSITION_TESTS=ON` to test ImGui without either application. A build that
already supplies the ImGui renderer includes these checks automatically.

```powershell
cmake --build $build --config $config --target origo-independent-graph-tests
ctest @tests -R '^origo-independent-graph'
# In the build with ImGui:
cmake --build $build --config $config --target origo-devtools-composition-tests
ctest @tests -R '^origo-devtools-composition'
python -B -m unittest discover -s src/app/tests/graphs
```

The unsuffixed Core cases use SPIR-V on a controlled device. Backend-suffixed tests use real
submissions and RGBA8 readback. On Windows, `-window-` tests operate on a private desktop.
Use `ctest @tests -N -V -R '^origo-(independent-graph|devtools-composition)'` to get the
commands with their shader paths. To qualify one device, append `--adapter <UUID-or-LUID>`
to each matching backend command and check the native validation logs. Automatic selection
can exit 77 when no adapter qualifies; an explicit request must not skip.

Only when the desktop is available, append `--desktop-pixels` to the **Python window
command** to check the four corners and Inspector text before and after resize, restore
and hiding. This puts the window on top. A private desktop pass does not qualify those pixels.

## Acceptance

For delivery, device qualification or baseline changes, check the required build and
registration list on the candidate. For a full regression with no skips, run this **instead
of** running the two scopes separately:

```powershell
$inventory = ctest @tests --show-only=json-v1 | ConvertFrom-Json
if ($LASTEXITCODE -or !$inventory.tests) { throw "No test inventory" }
foreach ($test in $inventory.tests) {
    $labels = ($test.properties | Where-Object name -eq LABELS).value
    $scopes = @($labels | Where-Object { $_ -cmatch '^(core|extended)$' })
    if ($scopes.Count -ne 1) { throw "Check scope: $($test.name)" }
}
$report = Join-Path (Resolve-Path $build) "regression-$config-$(Get-Date -Format yyyyMMdd-HHmmss-fff).xml"
Write-Host "Report: $report"
ctest @tests --output-junit $report
if ($LASTEXITCODE) { throw "Regression failed" }
$suite = ([xml](Get-Content -Raw $report)).testsuite
if ($suite.tests -ne $inventory.tests.Count -or $suite.skipped -ne 0 -or $suite.disabled -ne 0) {
    throw "Incomplete regression: see $report"
}
```

Collect device evidence separately for each required backend and adapter on the same
candidate. CTest can auto-select devices. For example, to compare the Viewer against
an existing [window and offscreen baseline](apps/viewer/README.md#courtyard-image-baseline),
use an active Windows desktop, Khronos synchronization validation for Vulkan and the
deployed Debug Layer for D3D12. Set `$adapter` to the listed UUID or `luid:<16 hex digits>`,
`$reference` to the corresponding same-driver manifest and `$out` to a fresh directory.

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

Keep the revision, build, device, driver, binding path, inputs, native logs, manifests and
first difference. Missing capabilities, layers, references, skipped cases and unbuilt paths
remain open. Offscreen evidence covers only offscreen output. Follow the milestone's
additional window, scene, scale, performance and memory requirements; measure performance
on fixed workloads with warm-up and repeated samples, separately from regression wall time.
