# Standalone scene

Use PowerShell 7 (`pwsh`) in an x64 Visual Studio developer shell. Copy this
directory to an application-owned location. Configure a fresh build per
backend. Use an absolute path to a separate Origo source tree.
The host adds Origo once with engine tests,
built-in apps and window presentation off. It needs no test library.

```powershell
$origo = (Resolve-Path .).Path
$run = Join-Path $origo ("build/tmp/" + [guid]::NewGuid().ToString("N").Substring(0, 6))
New-Item -ItemType Directory "$run/external/demo" -ErrorAction Stop | Out-Null
@{ owner = $env:USERNAME; purpose = "Standalone scene"; status = "running"
   updated = Get-Date -Format o } | ConvertTo-Json | Set-Content "$run/run.json"
Copy-Item "$origo/src/render/tests/standalone" "$run/external/demo/client" -Recurse
$client = "$run/external/demo/client"
$backend = "cpu" # or vulkan or d3d12
$build = "$run/$backend/build"
$app = "$run/$backend/install"
$options = @("-DORIGO_SOURCE_DIR=$origo", "-DBACKEND=$backend", "-DORIGO_RHI_WINDOW=NONE")
if ($backend -eq "d3d12") { $options += "-DORIGO_DEPLOY_D3D12_DEBUG_LAYER=ON" }
cmake -S $client -B $build -G Ninja -DCMAKE_BUILD_TYPE=Release @options
if ($LASTEXITCODE) { throw "Configure failed" }
cmake --build $build --target scene --verbose
if ($LASTEXITCODE) { throw "Build failed" }
cmake --install $build --prefix $app
if ($LASTEXITCODE) { throw "Install failed" }
```

The CPU build requests only `origo::render`. Run `& "$app/scene.exe"` from
another directory. Require exit zero, the foreign, in-use, capacity and stale
ID rejections, a valid edit at revision 10 and successful release. Deleting
Right invalidates its ID immediately. Its slot cannot be recycled before the
deletion is published and retired.

On Windows the GPU build requests `origo::render_session` and BCrypt.
It builds the offline compiler or accepts a compatible host executable via
`-DORIGO_SHADERC_EXECUTABLE=<absolute path>`. The build makes the Render
programs for the chosen backend. The default build installs the six direct
raster containers named by `origo_deploy_scene_raster` in `SceneShaders`
beside the executable. D3D12 also needs the installed Agility directory. Do not add
the build or tool directory to the runtime search path.

Use the [RHI adapter and validation instructions](../../../rhi/tests/README.md#validation-evidence).
Select the same device for both backends. Run with synchronization validation
on Vulkan or the deployed Debug Layer on D3D12. Keep standard error for the
layer and teardown checks. Run the following once with each value of
`$observe` and compare the five RGBA files and business receipts. Diagnostics
request the scene graph snapshot and compare its submitted draws with the
receipt. The normal path uses a copy pass and no observation services.

The checker reads `scene.log` as UTF-8. Windows PowerShell 5.1 writes UTF-16LE
with `>`, which prevents the checker from recognizing frame and shutdown records.

```powershell
$adapter = Read-Host "Adapter UUID or luid:<16 hex digits>"
$observe = $false
$flags = @()
if ($observe) { $flags += "--diagnostics" }
$out = "$run/$backend/output-$observe"
New-Item -ItemType Directory $out -ErrorAction Stop | Out-Null
Push-Location $out
try {
    & "$app/scene.exe" $adapter @flags 2> stderr.log |
        Set-Content -LiteralPath scene.log -Encoding utf8NoBOM -ErrorAction Stop
    if ($LASTEXITCODE) { throw "See scene.log and stderr.log" }
    python -B "$client/check.py" . @flags
    if ($LASTEXITCODE) { throw "Scene result failed" }
} finally { Pop-Location }
```

## Independent checks

The identity view has a 90 degree vertical field of view. At depth four the
two squares project to 24 pixels each. The checker uses top-left coordinates
on the 128 by 96 linear RGBA8 output. It checks every pixel, allowing either
adjacent color on the shared diagonal. Left stays red below and green above
at (40, 54) and (40, 42).

| Frame | Right at rows 54 and 42 | Expected upload |
| --- | --- | --- |
| 1 | Red and blue at x = 88 | One shared mesh and all tables |
| 2 | Black at 88, red and blue at 112 | One instance |
| 3 | Exactly the previous image with a new publication and color | None |
| 4 | Red and green at 112 | One material mapping |
| 5 | Black at 112 | One instance |

For negative controls use separate copies of a passing output. Replace
`2.rgba` with `1.rgba`, change only frame 2's scene identity, or substitute
frame 2's imported color revision in frame 3. Require the checker to exit
one at the affected pixel or field. Restore the original copy and require
success. In separate installation copies omit `Geometry.orsc` or replace it
with the other backend's file. Require exit one naming the unreadable or
wrong program, no other errors, no frame receipt and no images in a new
working directory. Restore the matching file and rerun in another fresh
directory. Follow the repository's acceptance and cleanup rules.

## Application color pass

For a separate Windows run, set `$backend` to `vulkan` or `d3d12` and add
`$options += "-DSCENE_COLOR_PASS=ON"` before configuring a new build above.
Use the same install and PowerShell 7 run steps with `check_color.py` in
place of `check.py`. Run with and without diagnostics in fresh directories.
The application links `origo::shader` and builds its own program with
`origo_add_shaders`. Install `Project/SwapChannels.orsc` alongside the six
scene programs. Neither a compiler nor a window is needed to run it.

This experiment uses the direct raster path. The application supplies
`SceneViewDesc::colorPass`, a borrowed graphics pipeline on the same device.
Keep it alive through cancellation or GPU completion. Its vertex shader
generates one full-screen triangle from vertex IDs. Use a linear RGBA8
target, opaque writes, no depth and a four-byte push range at offset zero.
Render binds the sampled geometry color there for the fragment shader.
The extra draw uses one sampled view and a transient RGBA8 texture. Omitting
the pipeline writes geometry directly to the exported color. An explicitly
invalid handle must fail. Both paths use the same output graph.

With lighting off and both squares stationary, require red, blue, red at
(40, 54) and (88, 54), green throughout at (40, 42) and blue, red, blue at
(88, 42). Require alpha 255 there and 153 at the clear pixel (0, 0). Compare
all bytes after swapping only red and blue, then require the original image
again. With diagnostics, trace the recorded draw bindings and the exported
producer. The output draw must sample the imported color and its whole range
on every frame, including runs without scene diagnostics.

In a fresh installation copy, remove the project program or replace only
that file with the opposite backend's program. Require one original frame,
an error naming the missing or incompatible program and exit one. Restore
the file and rerun all three frames. In a copy of successful output, replace
`2.rgba` with `1.rgba` and require rejection at (40, 54). Keep the default
five-frame run as a separate regression.

### Mesh input for the application color pass

Use another fresh Windows build per backend. Set `$backend` to `vulkan` or
`d3d12` and append `"-DSCENE_MESH_COLOR=ON"` to `$options` before configuring.
This selects the three-frame color pass with an unlit Mesh request on every
frame. The CPU and variable-resolution configurations reject this option.
With Visual Studio, replace the three CMake invocations above with

```powershell
cmake -S $client -B $build -G "Visual Studio 18 2026" -A x64 @options
if ($LASTEXITCODE) { throw "Configure failed" }
cmake --build $build --config Release --target scene
if ($LASTEXITCODE) { throw "Build failed" }
cmake --install $build --config Release --prefix $app
if ($LASTEXITCODE) { throw "Install failed" }
& "$app/scene.exe" --check-programs
if ($LASTEXITCODE) { throw "Program verification failed" }
```

The offline check opens the installed bytes without creating an RHI instance.
Require the six raster, three Compact and five Mesh programs in `SceneShaders`
and the project swap in `Project`. Check the SHA-256 records and the logged
entry points, profile and binding for the chosen backend. In separate copies,
omit the resolve or swap, substitute a foreign container, or change the final
byte of `ResolveVisibility.orsc` without changing its timestamp. Each offline
check must fail by filename. Restore each file and require success.

Before running the device test, qualify the same adapter and backend for a
zero-group and a one-group indirect Mesh draw and exact linear RGBA8 byte
round trips. Check the loader, validation layer and actual Mesh limits and
programs. Use a unique UUID or LUID. Require Mesh support at selection and
creation and the enabled binding strategy in the log. Stop on a mismatch.
Keep validation enabled for both diagnostics settings. Follow the run steps
above, replacing only the checker invocation with

```powershell
python -B "$client/check_color.py" . --mesh @flags
```

Require the same five probes, complete images and exact channel permutation
as the direct color run. Verify one indirect draw, no direct geometry draws,
four available work items, culling on, no truncation and no lighting or work
observation. With diagnostics, follow the indirect argument and the visibility
attachment through the sampled resolve and optional swap to the final export.
The resolve uses one sampled view and one transient linear color. The swap
adds one of each only on frame two. The output graph samples the leased final
color in both runs. Compare all three images across diagnostics settings.
Each new Mesh visibility record includes the actual scene graph pass count.
In a copy, set the visibility producer, resolve or final pass to that count
and require rejection. Keep related fields consistent, including `lastDraw`.
The checker accepts older logs with no counts but cannot establish their
upper bounds. A mixture of bounded and unbounded records is invalid.
In separate output copies, substitute the unswapped second image, change the
sampled visibility version, export the resolved input on frame two, or change
the same background alpha byte in all images. Require rejection and verify
the restored outputs.

## Scene resolution

For a separate Windows run, configure the same client with
`-DSCENE_RESOLUTION=ON` in a fresh directory. This selects a procedural
application color pass in place of the channel swap. Install as above and
use `check_resolution.py` in place of `check.py`, with and without
`--diagnostics`. Keep both the deployed SceneShaders directory and
`Project/ResolutionPattern.orsc` from that build.

The first three views draw the original squares at 1280x720, 960x540 and
1280x720 into a fixed 1280x720 output. The first omits `fitSource`, the
last specifies it explicitly. Compare every byte of those two images.
Changing the last producer to the first must fail even when pixels match.

The remaining views use a step in each axis. At (1, 1), require red and
green near 128 in linear RGBA8 and 188 after shader sRGB encoding. The
two-axis alpha ramp must give 100 there. Check all rows including both
160-column black bars for the 800x600 view, the extra right column at
1281x720 and the extra bottom row at 1280x721. These are pre-UI offscreen
images. Check presentation and hardware sRGB encoding separately on an
actual window.
