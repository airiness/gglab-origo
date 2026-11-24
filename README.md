# Origo

Origo is an embeddable real-time renderer for experimenting with graphics algorithms. Its design lets an interactive viewer and headless tests run the same scenes and inspect intermediate rendering results. Its first target is Vulkan 1.4 on Windows.

Design decisions, the roadmap, acceptance criteria and recorded results live in the [Origo design documents](https://github.com/airiness/gglab-origo-docs).

| Folder | Contents |
|---|---|
| `src/core` | Platform detection and development assertions shared by all modules |
| `src/rhi` | The public RHI with Vulkan and D3D12 backends, and [its tests](src/rhi/tests/README.md) |
| `src/shader` | Shader container format and borrowed reader |
| `apps/sandbox` | The [sandbox](apps/sandbox/README.md), which clears a window or an offscreen target |
| `tools` | The format check, shared runner helpers and the [D3D12 tools](tools/d3d12/README.md) |

## Build on Windows

Install Visual Studio 2026 or 2022 with the x64 C++ tools and C++ CMake tools,
and Python 3.8 or newer for the tests. The default Windows build enables both
backends. Vulkan requires the Vulkan 1.4 SDK. CMake fetches the pinned D3D12
Agility SDK at first configure when D3D12 or its capability probe is enabled.
CMake also fetches the pinned JSON dependency for the sandbox.

Double-click [open-vs.bat](open-vs.bat) to generate
`build/windows-vs2026-x64/Origo.slnx` and open it in VS 2026, or run
`.\open-vs.bat windows-x64` for `build/windows-x64/Origo.sln` in VS 2022. The
launcher uses that Visual Studio's CMake and looks for a Vulkan 1.4 SDK. Set
`VULKAN_SDK` when configuring a Vulkan build by hand.

From the command line:

```powershell
cmake --preset windows-vs2026-x64
cmake --build --preset vs2026-develop
```

VS 2026 needs CMake 4.2 or newer. If `cmake` on PATH is older, use the one
under `Common7/IDE/CommonExtensions/Microsoft/CMake/CMake/bin/` in the VS 2026
installation. For VS 2022, use the `windows-x64` preset and the `develop`
build preset.

Each build has three configurations: `Debug`, `Develop` (optimized, with debug
symbols and development checks) and `Release`. Executables go to a folder
named after the configuration, for example
`build/windows-vs2026-x64/Develop/origo-sandbox.exe`.

Use separate build directories to configure and build a single backend.

```powershell
cmake --preset windows-vs2026-x64 -B build/vulkan-only -DORIGO_ENABLE_D3D12=OFF
cmake --build build/vulkan-only --config Develop
cmake --preset windows-vs2026-x64 -B build/d3d12-only -DORIGO_ENABLE_VULKAN=OFF
cmake --build build/d3d12-only --config Develop
```

The `origo::rhi` target exposes the same API in each configuration. It passes
`ORIGO_RHI_HAS_VULKAN` and `ORIGO_RHI_HAS_D3D12` as `0` or `1` to targets that
link to it. For a D3D12-only build, embedders set `InstanceDesc::backend` to
`BackendKind::D3D12`.

## Offline shader sample

On Windows x64, configure the sample explicitly and build its target:

```powershell
cmake --preset windows-vs2026-x64 -B build/shader-sample -DORIGO_BUILD_SHADER_SAMPLE=ON
cmake --build build/shader-sample --config Develop --target origo-shader-sample
```

The build obtains the locked Slang release and, with D3D12 enabled, the locked DXC
package. Set `ORIGO_SHADER_PACKAGE_CACHE` to a directory that contains those
original archives to use a local cache. CMake verifies the same hashes.

Run `build/shader-sample/apps/shader-sample/run/Develop/origo-shader-sample.exe`
to check the generated IDs against the deployed compute and graphics entries.
The adjoining `shaders/ToolchainSample/` contains `WriteBuffer.orsc` (compute,
with default and Boosted variants) and `DrawTriangle.orsc` (vertex and fragment).
The sample also accepts an explicit path to `WriteBuffer.orsc` with
`DrawTriangle.orsc` in the same directory. The sample manifest is in
[programs.json](apps/shader-sample/shaders/programs.json).

To validate the two outputs from a dual-backend build:

```powershell
$build = 'build/shader-sample'
$shaders = "$build/apps/shader-sample/run/Develop/shaders/ToolchainSample"
$dxc = "$build/_deps/origo_dxc-src/build/native/bin/x64"
foreach ($program in @('WriteBuffer', 'DrawTriangle')) {
    $extracted = "$build/shader-bytecode/$program"
    & "$build/Develop/origo-shaderc.exe" --dump "$shaders/$program.orsc" --extract "$extracted"
    foreach ($index in @(0, 1)) {
        & "$env:VULKAN_SDK/Bin/spirv-val.exe" --target-env vulkan1.4 "$extracted/$index.spv"
    }
    foreach ($index in @(2, 3)) {
        & "$dxc/dxv.exe" "$extracted/$index.dxil" -o "$extracted/validated-$index.dxil"
    }
}
```

## Tests

From a Windows desktop session:

```powershell
ctest --test-dir build/windows-vs2026-x64 -C Develop --output-on-failure
```

CTest registers the shared tests and those for the enabled backends. Configure
with `-DBUILD_TESTING=OFF` to leave the tests out of the build. The
runners that collect validation and pixel evidence are described next to their
code, in the [RHI tests](src/rhi/tests/README.md) and the
[sandbox](apps/sandbox/README.md).
