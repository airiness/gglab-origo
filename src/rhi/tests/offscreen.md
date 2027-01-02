# Offscreen RHI checks

Use the [test build](README.md#build-and-run) for CTest and
[select an adapter](README.md#select-an-adapter) for native captures.
For an existing archive, skip to [offline verification](#verify-saved-runs).

## Offscreen-only builds

Set `ORIGO_RHI_WINDOW` before adding Origo. The default is `WIN32` on Windows and
`NONE` elsewhere. `NONE` excludes native window surfaces, swapchains and presentation
probes from both backends. It still allows adapter selection, including DXGI.
A windowed Viewer or the Windows bindless ABI probe requires `WIN32`.
Use the same build of `origo::rhi` for all consumers. It propagates the
`ORIGO_RHI_HAS_WIN32_SURFACE` definition. Both builds provide the same
`<origo/rhi/Surface.h>`. Only Win32 exports the additional include directory for
[window creation](presentation.md#win32-lifecycle-and-settlement).

For the [standalone clear](#standalone-gpu-consumer), add
`-DORIGO_RHI_WINDOW=NONE` to each single-backend configure command. For a combined
engine build, add it to the [Develop setup](../../../TESTING.md#core) with both
backends, tests and RenderGraph enabled, and disable windowed applications and the
bindless ABI probe. Build the default targets, including `origo_rhi_public_headers`.
Run the in-memory window contracts, graph settlement and rejection test.

```powershell
ctest @tests -R '^origo-(rhi-(offscreen-instance$|contract-window-)|rendergraph-execution$)'
```

An explicit presentation request must return a backend error before native instance
or factory creation. A window-capable build can also run offscreen. In that build,
trying to create a surface on an offscreen instance is a usage error.

For delivery, use the compiler flags of an external target linked to `origo::rhi`.
In both builds the common header alone must expose neither `Win32WindowHandle`
nor `win32::CreateSurface`, and the old `Surface::Create(instance, {})` must fail.
In a `NONE` build, verify that including `<origo/rhi/win32/Surface.h>` fails
with a missing header diagnostic.
Inspect compiler dependencies, library members, link maps and direct imports
(`dumpbin /imports` on Windows). Default linker inputs and modules loaded indirectly
do not prove API use. Trace the host and RHI from startup to exit. Check Vulkan
instance and device extensions and feature chains in a separate API dump. Check DXGI
enumeration and exclude window creation, validation, association, surface operations,
swapchain creation, acquisition and presentation. Calibrate the traces with a real
window and repeat the known-pixel clear with observers disabled.

## Standalone GPU consumer

Copy [consumer](consumer) anywhere. On Windows x64, build one request per fresh
directory. The project adds Origo once with its applications, tests, Graph,
Render and observers off. It records commands directly on the graphics queue.

| Request | Direct links | Files beside `consumer.exe` |
|---|---|---|
| `clear` | `origo::rhi` | None for Vulkan |
| `triangle` | `origo::rhi`, `origo::shader`, Windows BCrypt for SHA-256 | `DrawTriangle.orsc` |

Both D3D12 installs also include the Agility runtime in `D3D12/` and, for
validation, its Debug Layer. RHI exposes Core transitively. Its backends use
the public shader ABI internally even for clear. The container reader library
is only linked for the draw. Neither consumer needs the compiler.

Start in the Origo root with CMake on PATH. Choose `vulkan` or `d3d12` and
`clear` or `triangle`. For the draw only, set `$shaderc` to an absolute path
to a compatible host `origo-shaderc.exe` with Slang and, for DXIL, DXC.
The offline step below can run separately. Send the generated header, container
and original digest to the consumer build. Keep the digest from a successful
production run when testing replacements.

```powershell
$backend = "vulkan"
$request = "clear"
$root = $PWD.Path
$work = "$root/build/tmp/gpu-$(Get-Date -Format yyyyMMdd-HHmmss-fff)"
& {
    $ErrorActionPreference = "Stop"
    New-Item -ItemType Directory -Path $work | Out-Null
    Copy-Item "$root/src/rhi/tests/consumer" "$work/client" -Recurse
    $options = @("-DORIGO_SOURCE_DIR=$root", "-DBACKEND=$backend", "-DREQUEST=$request")
    if ($backend -eq "d3d12") { $options += "-DORIGO_DEPLOY_D3D12_DEBUG_LAYER=ON" }
    if ($request -eq "triangle") {
        $dir = "$work/prebuilt"
        $target = if ($backend -eq "vulkan") { "--spirv" } else { "--dxil" }
        & $shaderc $target --manifest "$root/src/rhi/tests/triangle/shaders/programs.json" `
            --program ToolchainSample::DrawTriangle --output-directory $dir `
            --stamp "$dir/DrawTriangle.stamp" --configuration Release
        if ($LASTEXITCODE) { throw "Shader production failed" }
        $digest = (Get-FileHash "$dir/DrawTriangle.orsc" -Algorithm SHA256).Hash
        $options += @("-DTRIANGLE_DIR=$dir", "-DTRIANGLE_SHA256=$digest")
    }
    cmake -S "$work/client" -B "$work/build" -G "Visual Studio 18 2026" -A x64 @options
    if ($LASTEXITCODE) { throw "Configuration failed" }
    cmake --build "$work/build" --config Release --target consumer --verbose
    if ($LASTEXITCODE) { throw "Build failed" }
    cmake --install "$work/build" --config Release --prefix "$work/install"
    if ($LASTEXITCODE) { throw "Install failed" }
    $exe = "$work/install/consumer.exe"
    & $exe --list
    if ($LASTEXITCODE) { throw "Enumeration failed" }
    $adapter = Read-Host "Unique luid:<16 hex digits> from the list above"
    $previous = $PWD
    try {
        Set-Location (New-Item -ItemType Directory "$work/run").FullName
        & $exe $adapter
        if ($LASTEXITCODE) { throw "GPU check failed" }
    } finally {
        Set-Location $previous
    }
}
```

For acceptance, use the same single-node LUID on both backends during one boot.
Set [synchronization validation](../../../tools/vulkan_layers.py) or
`ORIGO_D3D12_DEBUG_LAYER=1` in the launch environment and check the
[native logs](README.md#validation-evidence). Inspect the compiler inputs,
link line, imports and loaded DLLs. Expect graphics submission 1, completion 1
after Wait and Query, 35 pixels and `shutdown=ok`. Check the packed 7 × 5
`output.rgba` independently against the [red step](recipes/red-cyan.json)
or the [triangle recipe](recipes/draw-triangle.json). Only the triangle's
green channel has a tolerance of one.

For each negative case copy the triangle install and use a new working
directory containing a valid decoy `DrawTriangle.orsc`. Change only the file
beside the EXE. Remove it, replace it with the other backend's container,
or substitute a different build with the same IDs and profile. Require exit 1,
the expected path and a diagnostic (`cannot open`, `missing device profile`
or `stale or substituted container`), no submission and no output. Restore
the original file and rerun the same EXE in another fresh directory.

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
