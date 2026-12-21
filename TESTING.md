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
| Python checks and runners | `python -m unittest discover -s tools/tests`, or use `src/rhi/tests` or `apps/sandbox/tests` as the start directory |
| Dependencies, options or public headers | [Consumer builds](.github/workflows/consumer-builds.yml), including `python tools/check_reader_only.py` on Linux; check the affected backend and feature combinations |
| Bindings, queues or presentation | [RHI validation and traces](src/rhi/tests/README.md#validation-evidence) |
| Adapter selection, clear capture or archived NPY files | [RHI clear and offline recipe checks](src/rhi/tests/README.md#offscreen-recipes), including strict validation on each available backend |
| DrawTriangle, shader deployment or graph timestamps | [Manual and RenderGraph triangle checks](src/rhi/tests/README.md#drawtriangle-and-graph-timing), including a graph-disabled build and the four timing modes with CPU instrumentation disabled |
| Window resizing, image return, graph cancellation or shutdown deadlines | [Win32 lifecycle and settlement](src/rhi/tests/README.md#win32-lifecycle-and-settlement), including the Viewer cancellation timeout when the shutdown policy changes |
| Desktop input, presentation or deployment | [Sandbox](apps/sandbox/README.md), [Viewer](apps/viewer/README.md#verification), [Hub handoff and console](apps/hub/README.md#verification) |
| Courtyard, work delivery, drawing or capture | [Full three-shot matrix for the affected modes](apps/viewer/README.md#offscreen-courtyard-regression) |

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
