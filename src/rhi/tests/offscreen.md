# Offscreen RHI checks

Use the [test build](README.md#build-and-run) for CTest and
[select an adapter](README.md#select-an-adapter) for native captures.
For an existing archive, skip to [offline verification](#verify-saved-runs).

## Queues and transfers

```powershell
ctest @tests -R '^origo-rhi-((linear-)?readback|texture-transfer|(vulkan|d3d12)-dynamic|d3d12-(waits|storage|removal|cancel-close-error))'
```

- Vulkan and D3D12 check resource use and retirement. Texture transfer checks
  an execution-only discard after clear followed by a whole-texture upload
  and readback in the same batch. See also [shader barriers](gpu-probes.md#shader-barriers).
- D3D12 tests fence wait retries after timeout and command storage reset during
  recording. Debug and Develop also remove one of two devices on the same
  adapter. CTest enables the deployed Debug Layer for `origo-rhi-texture-transfer-d3d12`.

## Offscreen recipes

`origo-rhi-readback-tests` needs no application, shader compiler or RenderGraph.
Core reopens two captured frames. Extended adds adapter enumeration and
256-byte row alignment. The padded D3D12 test requires Debug Layer evidence
when the layer is deployed.

```powershell
ctest @tests -R '^origo-rhi-(recipe-reader$|adapters-|clear-)'
$clear = "src/rhi/tests/run_clear_recipe.py"
python -B $clear --exe "$bin/origo-rhi-readback-tests.exe" --backend $backend `
    --adapter $adapter --row-alignment 256 --strict-validation --output "$out/clear"
if ($LASTEXITCODE) { throw "Clear capture failed" }
python -B $clear --verify "$out/clear" --strict-validation
```

`--capture-clears` takes eight normalized RGBA channels from [red-cyan.json](recipes/red-cyan.json).
Check both graphics completion points and both 7 × 5 RGBA8 images. A mismatch
reports the frame, pixel and expected and observed RGBA. `--row-alignment`
sets `--readback-row-alignment`. Omit it for the backend default. D3D12 also
uses a nonzero placed-footprint offset.

Keep `manifest.json`, both `uint8[5,7,4]` NPY arrays and `loader.log` or
`d3d12.log` together. [Strict validation](README.md#validation-evidence) requires
synchronization validation on Vulkan or probe, device and DXGI reports on D3D12.

Omit `--adapter` to select the first usable device. Explicit IDs must be unique
across all candidates, including rejected ones. Only `--ctest` can skip when
automatic selection confirms no suitable device. An unavailable backend,
unconfirmed teardown or child failure fails the run.

## DrawTriangle and graph timing

Supply `ORIGO_SHADERC_EXECUTABLE` or set `ORIGO_BUILD_SHADERC=ON` on Windows x64.
Use `spirv_1_6` for Vulkan on Linux or Windows and `sm_6_6` for D3D12 on Windows.
Both paths load `shaders/ToolchainSample/DrawTriangle.orsc`.

| Configuration | Targets and checks |
|---|---|
| Manual | Build `origo-rhi-triangle-tests`. With RenderGraph off, Core runs `origo-rhi-triangle-<backend>`. |
| `ORIGO_BUILD_RENDERGRAPH=ON` | Also build `origo-rendergraph-triangle-tests`. Core compares both paths in `origo-rendergraph-triangle-<backend>`. Extended checks graph timing. |
| Deployment | Also build `origo-rhi-readback-tests` for an independent clear without a shader. |

```powershell
ctest @tests -R '^origo-(rhi-triangle-|rendergraph-(triangle-|gpu-timing-))'
```

The combined check launches each program through `PATH` from a separate
working directory. Each draws three vertices over black.

- Require graphics completion at value 1 and all 35 pixels equal to
  `[0, 128, 255, 255]` with tolerance 1 on green only.
- Match backend, device and copy footprint. Require exact channel agreement
  between paths and keep the first differing coordinate.
- Check `Undefined` → `ColorAttachment` → `CopySource` and visibility of the
  copied buffer to `HostRead`.

### Keep a comparison

For a manual-only run, omit `--graph $graph`, skip timing and
[verify the manual directory](#verify-saved-runs).

```powershell
$triangle = "src/rhi/tests/run_triangle.py"
$manual = "$bin/origo-rhi-triangle-tests.exe"
$graph = "$bin/origo-rendergraph-triangle-tests.exe"
$capture = @("--backend", $backend, "--adapter", $adapter, "--strict-validation")
python -B $triangle @capture --manual $manual --graph $graph --output "$out/triangle"
if ($LASTEXITCODE) { throw "Triangle capture failed" }
python -B $triangle @capture --graph $graph --timing --output "$out/timing"
if ($LASTEXITCODE) { throw "Graph timing failed" }
```

Keep each manifest, NPY and native log together. The `off`, `graph`, `draw` and
`all` modes use 0, 2, 4 and 6 markers, adding the graph, DrawTriangle and
ReadColor in order. Device, graph, barriers, submission, layout and pixels
must agree. Durations may differ. The runner checks the clock and recomputes
intervals from raw ticks, valid-bit wrap and the recorded upper bound.
Repeat with `ORIGO_ENABLE_PROFILING=OFF` to isolate GPU timing.

### Check shader deployment

`origo-rhi-triangle-deployment-<backend>` puts a valid decoy in the working
directory and checks missing and truncated deployed files for each executable.
With both profiles it also tests a valid container containing only the other
profile. A single-backend build must reject the unavailable backend before
opening the file. For standalone deployment checks with `--shaderc`, pass
[programs.json](triangle/shaders/programs.json) as `--manifest` too.

## Verify saved runs

Choose the command matching the archive. For the runs above, use `$archive = $out`
in place of the prompt.

```powershell
$archive = Read-Host "Directory containing the saved runs"
python -B src/rhi/tests/run_clear_recipe.py --verify "$archive/clear" --strict-validation
python -B src/rhi/tests/run_triangle.py --verify "$archive/triangle" --strict-validation
python -B src/rhi/tests/run_triangle.py --verify "$archive/timing" --timing --strict-validation
```

The triangle reader expects a `manual` and `graph` pair or all four timing
directories. For a single path, use the recipe reader. Replace both `manual`
arguments with `graph` to check that path.

```powershell
python -B src/rhi/tests/run_clear_recipe.py --verify "$archive/triangle/manual" `
    --recipe src/rhi/tests/recipes/draw-triangle.json --execution manual
```

The recipe reader accepts manifest versions 1–3 without an executable, GPU,
SDK or NumPy. Preserve the recipe bytes for the digest and pass `--recipe`
for early `step0-clear/v1` files. Strict verification rejects ordinary captures.
The reader rechecks recorded strict evidence even without the flag.

CPU tests `origo-rhi-recipe-reader` and `origo-rhi-triangle-reader` cover file,
diagnostic, pixel and timing failures even without a shader compiler.
