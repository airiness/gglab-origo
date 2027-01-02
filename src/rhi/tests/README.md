# RHI tests

Run PowerShell from the repository root. Start with [CPU checks](#without-a-gpu),
[build the tests](#build-and-run) or [verify saved runs](offscreen.md#verify-saved-runs).

## Choose a check

| Change | Start here | Required environment |
|---|---|---|
| Queue, resource or submission contracts | [Controlled tests](#without-a-gpu) | CPU |
| External RHI and Shader builds | [Standalone GPU consumer](offscreen.md#standalone-gpu-consumer) | Windows x64 GPU, prebuilt program for the draw |
| Readback, transfers or retirement | [Queues and transfers](offscreen.md#queues-and-transfers) and [two clears](offscreen.md#offscreen-recipes) | GPU |
| Shader deployment, drawing or graph timing | [DrawTriangle](offscreen.md#drawtriangle-and-graph-timing) | GPU and matching shader profile |
| Timestamp queries, clocks or overhead | [Timestamp checks](gpu-probes.md#timestamp-checks) | CPU contracts, GPU for native intervals |
| Descriptors, dispatch or pipelines | [Bindless GPU probes](gpu-probes.md#bindless-gpu-probes) | CPU contracts, Windows x64 for device probes |
| Texture synchronization | [Shader barriers](gpu-probes.md#shader-barriers) | CPU rejection cases and native GPU |
| Window host, resize or shutdown | [Win32 lifecycle and settlement](presentation.md#win32-lifecycle-and-settlement) | Windows desktop, unlocked for visible pixels |
| Presentation modes or swapchain retirement | [Swapchain checks](presentation.md#swapchain-checks) | CPU contracts, Windows desktop for native checks |

## Without a GPU

Test the Python readers and runners without building Origo.

```powershell
python -B -m unittest discover -s src/rhi/tests
```

After [building](#build-and-run), test shared contracts, adapter selection,
native result classification and presentation with controlled inputs.

```powershell
ctest @tests -R '^origo-rhi-(contract-|adapter-selection$|(vulkan|d3d12)-(classification|presentation)$)'
```

The fake backend covers queue identity, submission failures, resource retirement
and swapchain faults. Controlled presentation tests check native arguments.

## Build and run

Run the [Develop setup in TESTING.md](../../../TESTING.md#running-origo-checks)
to define `$build`, `$config` and `$tests`. Use a top-level build with
`BUILD_TESTING=ON`. For VS 2022, replace `windows-vs2026-x64` with `windows-x64`.

```powershell
$rhiTests = '^origo-(rhi-|rendergraph-(triangle-|gpu-timing-))'
ctest @tests -R $rhiTests -N
ctest @tests -R $rhiTests -L '^core$'
ctest @tests -R $rhiTests -L '^extended$'
```

`-N` lists registered checks, including the RenderGraph variants of DrawTriangle.
Both Core and Extended can use a GPU. Dual-backend builds also register
`origo-rhi-backends` to exercise Vulkan and D3D12 in one process.

## Validation evidence

For each enabled backend, pin the adapter, check its identity in native logs
and use fresh output paths. Keep the [acceptance evidence](../../../TESTING.md#acceptance).

- **Vulkan** needs Khronos synchronization validation for strict checks and
  the API dump layer for `--api-dump` traces.
- **D3D12** needs `-DORIGO_DEPLOY_D3D12_DEBUG_LAYER=ON` for strict checks.
  For direct readback and queue runs, set `ORIGO_D3D12_DEBUG_LAYER=1` to
  collect device and DXGI diagnostics. See [Agility SDK diagnostics](../../../tools/d3d12/README.md#diagnostics).

### Select an adapter

Continue in the build session. `origo-rhi-readback-tests` lists basic graphics
support. Presentation and Bindless have additional requirements.

```powershell
$bin = "$build/$config"
$backend = "vulkan"  # or "d3d12"
& "$bin/origo-rhi-readback-tests.exe" --backend $backend --list-adapters
if ($LASTEXITCODE) { throw "Adapter listing failed" }
$adapter = Read-Host "Vulkan UUID or D3D12 LUID as printed"
if (!$adapter) { throw "Choose an adapter" }
if ($backend -eq "d3d12") {
    if ($adapter -notmatch '^[0-9a-f]{16}$') { throw "Expected 16 hex digits" }
    $adapter = "luid:$adapter"
}
$out = "$build/rhi-$backend-$(Get-Date -Format yyyyMMdd-HHmmss-fff)"
New-Item -ItemType Directory -Path $out -ErrorAction Stop | Out-Null
```

| Program | Vulkan `--adapter` | D3D12 `--adapter` |
|---|---|---|
| Clear and DrawTriangle recipes | UUID or LUID if available | LUID |
| Window and swapchain runners | UUID | LUID |
| `run_timestamps.py` | LUID | LUID |
| Bindless device probes | Case-sensitive name substring | Case-sensitive name substring |

The setup adds the `luid:` prefix to the 16 hex digits printed for D3D12.
For cross-backend comparisons, use a single-node Windows adapter whose LUID
is unique on both lists during this boot. On Linux, use a Vulkan UUID for
offscreen runs and omit `.exe`.

Record [skips](../../../TESTING.md#exit-codes) separately. Exit 77 never
qualifies a device. A pinned window or recipe run must use the requested
device or fail.
