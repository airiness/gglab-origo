# Origo

Origo is an embeddable real-time renderer for experimenting with graphics
algorithms. The Windows [sandbox](apps/sandbox/README.md) uses the same RHI on
Vulkan 1.4 and Direct3D 12 to clear a window or an offscreen target.

See the [design and roadmap](https://github.com/airiness/gglab-origo-docs).

## Build on Windows

Install Visual Studio 2026 or 2022 with the x64 MSVC and CMake tools, and
Python 3.8 or newer for the default build. CMake fetches the Vulkan build
dependencies, the D3D12 Agility SDK, and the offline shader toolchain.
Executables linked to the Vulkan backend need the system `vulkan-1.dll` at
startup, even when you select D3D12. To run Vulkan, use a loader and graphics
driver that support Vulkan 1.4.

Run [open-vs.bat](open-vs.bat) without arguments to choose **All**, **Sandbox**,
**RHI**, or **RenderGraph**. If both Visual Studio versions are available, the
next menu offers **Auto** (prefers VS 2026), **VS 2026**, and **VS 2022**. If one
version is available, the launcher uses it directly. It prints the selected
CMake preset before configuring the build tree.
Pass `windows-vs2026-x64` for VS 2026 or `windows-x64` for VS 2022 to select
that version explicitly. With arguments, the launcher opens directly and
prefers VS 2026 when no preset is specified. It refreshes the solution on each run.
Use `open-vs.bat sandbox` to open the Sandbox and its project dependencies.
`open-vs.bat rhi` and `open-vs.bat rendergraph` open the respective modules,
their test projects, and their dependencies. Each workspace uses the same
build tree as the full solution for its preset. To select a Visual Studio version,
append `--preset windows-vs2026-x64` or `--preset windows-x64` to the workspace command.
Both presets include the sandbox, RenderGraph, shader compiler, and shader
sample. In Solution Explorer, find `origo_rendergraph` under **Engine → RenderGraph**
and its compile, execution, and pass tests under **Tests → RenderGraph**.
Shader compilation, output checks, and deployment projects are under
**Build Infrastructure → Shaders**, including the bindless shaders used by
the native pass tests.

To build and run from PowerShell:

```powershell
cmake --preset windows-vs2026-x64
cmake --build --preset vs2026-develop
.\build\windows-vs2026-x64\Develop\origo-sandbox.exe
```

The VS 2026 preset requires CMake 4.2 or newer. For VS 2022, use the `windows-x64`
and `develop` presets. The Windows build enables both backends by default.
For D3D12-only, configure with `-DORIGO_ENABLE_VULKAN=OFF` to skip Vulkan build
and runtime dependencies. For Vulkan-only, use `-DORIGO_ENABLE_D3D12=OFF` to
skip the Agility SDK.

## Math module

Targets that need Origo's projection conventions link `origo::math` and include
`<origo/math/Math.h>`. They use GLM types directly with the default configuration.
Set `ORIGO_BUILD_MATH=ON` to enable the module without a built-in consumer.
The Windows GPU readback test requests it automatically; clear-only and
shader reader builds do not. To configure without downloading GLM, set
`ORIGO_MATH_PACKAGE_CACHE` to a directory containing `glm-1.0.3.tar.gz`.
CMake checks the same locked SHA-256 for local and remote archives.

## Shader toolchain

`origo-shaderc` compiles Slang to SPIR-V or DXIL, packages each program in
an `.orsc` container, and generates C++ IDs and shared-layout checks.
`origo::shader` reads the containers without compiler dependencies.

`ORIGO_SHADER_PROFILES` defaults to the profiles of the enabled RHI backends.
Set it to `spirv_1_6`, `sm_6_6`, or a semicolon-separated list of both to
select profiles explicitly. With `ORIGO_BUILD_SHADERC=ON` and both RHI backends
disabled, an explicit profile list builds the compiler without the RHI SDKs.

Build and run the offline sample from PowerShell with the VS 2026 preset:

```powershell
cmake --preset windows-vs2026-x64
cmake --build --preset vs2026-develop --target origo-shader-sample
.\build\windows-vs2026-x64\apps\shader-sample\run\Develop\origo-shader-sample.exe
```

The sample, Sandbox triangle and `WriteBuffer` tests use the artifacts from
`origo-toolchain-sample-shaders`. This target builds the sample
[manifest](apps/shader-sample/shaders/programs.json) without building any of
those programs. To compile shaders in an embedding project, use
`origo_add_shaders()`; see the
[shader CMake guide](https://github.com/airiness/gglab-origo-docs/blob/main/notes/shader-toolchain.md#cmake-shader-usage).
