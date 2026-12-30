# Running Origo checks

Choose the smallest check that can expose the failure. Reuse compatible incremental
build trees. Give each run separate output.

| When | What to check |
|---|---|
| During development | Build the affected target and select relevant [Core](#core) cases. For documentation alone, check the diff, links and instructions. |
| At feature completion | Cover the affected consumers, backends, failures and recovery with relevant Core and [Extended](#extended) checks. Include required pre-merge checks. |
| At a milestone, platform qualification or baseline change | Follow [Acceptance](#acceptance) for the required candidate, configurations and devices. |

Check risky changes early, especially multi-queue synchronization, resource lifetime,
public interfaces and layouts, presentation, deployed binaries and known serious
regressions. Reuse results only while the behavior, dependencies, inputs, environment,
artifact identity and criteria still match and no new evidence contradicts them.
Record the original scope. A new commit alone does not invalidate results or qualify
a new binary.

For a full build, run from the repository root in PowerShell.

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

For manual Develop builds, pass `"-DCMAKE_USER_MAKE_RULES_OVERRIDE_CXX=$PWD/cmake/Develop.cmake"`
on the first configure to initialize the compiler and linker flags from RelWithDebInfo.
If `CMAKE_CXX_FLAGS_DEVELOP` is already cached as empty, use a fresh build directory or
`cmake --fresh` with all your original options and the override. The Windows presets include it.

## Core

Filter by name or label for the affected behavior. The first command runs all of Core.
Add `-N` to inspect the selection without running it.

```powershell
ctest @tests -L '^core$'
ctest @tests -L '^core$' -R '^origo-rhi-'
ctest @tests -L '^core$' -L '^viewer$'
```

Core covers scripted failure cases, small GPU probes and readbacks, Viewer publication and world
checks, and reduced courtyard captures. It can use real GPUs. Beyond the scope labels, only
`viewer`, `hub`, `app`, `tools`, `platform`, `window`, `capture` and `gpu` are registered as CTest labels,
and `gpu` only marks some device tests (excluding it does not select a CPU-only suite). Filter
other modules by name with `-R`; RenderScene tests include `render-scene` in their names rather
than an `origo-render-` prefix.

## Extended

Select the extra cases for affected modules, toolchains and platforms.
Extended adds native queue and swapchain scenarios, capacity and rejection cases, shader
compiler checks, and GPU synchronization tests. Use a Windows desktop session for swapchains.

```powershell
ctest @tests -L '^extended$'
ctest @tests -L '^extended$' -R 'bindless|shader'
```

Each top-level Origo test has **one** scope label, `core` or `extended`, set at registration.
Extended runs only the additional cases. Omit `-L` (`ctest @tests`) to run both scopes once,
optionally keeping `-R` or another label filter. An empty selection is an error.

Also run the affected checks outside CTest. Detailed module recipes live in their own READMEs:

| Area | Checks |
|---|---|
| C++ or Slang | Run `python tools/check_format.py` before handoff. |
| Module boundaries or dependencies | Check include and link direction and run `python tools/check_module_boundaries.py`. |
| Python checks and runners | Run `python -B -m unittest discover -s <directory>` in turn for each affected suite (`tools/tests`, `src/rhi/tests`, `src/app/tests/graphs`, `apps/viewer/tests`). Check the count in each selected directory. |
| Dependencies, options or public headers | [Consumer builds](.github/workflows/consumer-builds.yml), including `python tools/check_reader_only.py` on Linux; verify affected standalone backend and module combinations (Profiling, RenderScene, RenderGraph, Math). |
| Shader toolchain or compute readback | [Shader tests](src/shader/tests/README.md) (offline containers, shared layout, incremental recovery, `WriteBuffer` GPU readback) |
| RHI, queues, bindings, swapchains or Win32 lifecycle | [RHI tests](src/rhi/tests/README.md#choose-a-check) (offscreen recipes, DrawTriangle and graph timing, timestamps, Bindless probes, swapchain and window checks) |
| App frame pacing, independent graphs or composition | [App tests](src/app/tests/README.md) (standalone `origo::app_pacing`, independent graph submissions, private and desktop ImGui composition) |
| Viewer scenes, pacing, profiling, measurements or capture | [Viewer tests](apps/viewer/tests/README.md) (window and offscreen checks, courtyard baselines and matrix, frame pacing, CPU/GPU profiling, measurement reports and display comparison) |
| Offline capture archives | [Clear, frozen measurement and Viewer Detailed packages, relocation and corruption checks](src/devtools/capture/README.md) |
| Hub handoff, console or VS workspaces | [Hub verification](apps/hub/README.md#verification) (`tools/check_vs_workspaces.py`, Viewer re-entry, profiler handoff, console checks) |

## Exit codes

- **0**: success.
- **1**: execution failure; Hub and Viewer also return **1** for invalid arguments.
- **2**: invalid arguments in RHI capture programs and recipe runners.
- **77**: skipped (for example, automatic adapter selection found no suitable device). A skipped
  test can still yield a successful CTest exit; record skips separately and never count 77 as a
  pass. Capture runners allow exit 77 only with `--ctest`; an explicit device failure must fail.
- **3**: the [offline package reader](src/devtools/capture/README.md) verified a valid
  package with a negative pixel verdict, unsuccessful measurement or Detailed content failure.
- **130**: standalone Hub console cancellation.
- **Offline measurement reader (`run_measurement.py --report`)**: returns **0** only for a
  verified successful report; returns **1** for a verified partial report (with member count and
  stop reason) or invalid data (with a diagnostic on stderr).

## Acceptance

For stage delivery, device qualification or baseline changes, check the required build options and
registered test inventory on the candidate. For a full regression with no skips, run this
**instead of** running Core and Extended separately:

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

Collect device evidence separately for each required backend and adapter on the same candidate,
since CTest can auto-select devices. Enable Khronos synchronization validation for Vulkan and
the deployed Debug Layer for D3D12. Follow the module recipes for per-adapter qualification,
including [Viewer device acceptance](apps/viewer/tests/acceptance.md#device-acceptance),
[RHI validation evidence](src/rhi/tests/README.md#validation-evidence) and
[Hub verification](apps/hub/README.md#verification).

Keep the revision, build, device, driver, binding path, inputs, native logs, manifests and
first difference. Missing capabilities, layers, references, skipped cases and unbuilt paths
remain open. Offscreen evidence covers only offscreen output. Follow the milestone's
additional window, scene, scale, performance and memory requirements; measure performance
on fixed workloads with warm-up and repeated samples, separately from regression wall time.
Preserve each acceptance run and verify the archive against the originals as described in
[the storage rules](AGENTS.md#build-and-verification-storage).
