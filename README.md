# Origo

Origo is an embeddable real-time renderer for experimenting with graphics
algorithms. The Windows [sandbox](apps/sandbox/README.md) uses the same RHI on
Vulkan 1.4 and Direct3D 12 to clear a window or an offscreen target.

See the [design and roadmap](https://github.com/airiness/gglab-origo-docs).

## Build on Windows

Install Visual Studio 2026 or 2022 with the x64 MSVC and CMake tools, and
Python 3.8 or newer for the default build. CMake fetches the Vulkan build
dependencies, the D3D12 Agility SDK, and the offline shader toolchain. Running
Vulkan requires a Vulkan 1.4 loader and a compatible graphics driver.

Open the solution with [open-vs.bat](open-vs.bat). The launcher looks for VS 2026
first and falls back to VS 2022 if no installation has the required tools.
Pass `windows-vs2026-x64` for VS 2026 or `windows-x64` for VS 2022 to select
that version explicitly. The launcher refreshes the solution on each run.
Both presets include the sandbox, tests, D3D12 capability probe, and shader
compiler and sample.

To build and run from PowerShell:

```powershell
cmake --preset windows-vs2026-x64
cmake --build --preset vs2026-develop
.\build\windows-vs2026-x64\Develop\origo-sandbox.exe --window
```

The VS 2026 preset requires CMake 4.2 or newer. For VS 2022, use the `windows-x64`
and `develop` presets. The Windows build enables both backends by default;
set `ORIGO_ENABLE_VULKAN` or `ORIGO_ENABLE_D3D12` to `OFF` for a single-backend
build.

## Shader toolchain

`origo-shaderc` compiles Slang to SPIR-V or DXIL for the enabled backends,
packages each program in a `.orsc` container, and generates C++ IDs and
shared-layout checks. `origo::shader` reads the containers without compiler
dependencies.

Build and run the offline sample from PowerShell with the VS 2026 preset:

```powershell
cmake --preset windows-vs2026-x64
cmake --build --preset vs2026-develop --target origo-shader-sample
.\build\windows-vs2026-x64\apps\shader-sample\run\Develop\origo-shader-sample.exe
```

The sample loads containers for the compute and graphics programs in its
[manifest](apps/shader-sample/shaders/programs.json). To compile shaders in an
embedding project, use `origo_add_shaders()`; see the
[shader CMake guide](https://github.com/airiness/gglab-origo-docs/blob/main/notes/shader-toolchain.md#cmake-shader-usage).
