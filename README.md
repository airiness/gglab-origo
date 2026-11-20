# Origo

Origo is an embeddable real-time renderer for experimenting with graphics algorithms. Its design lets an interactive viewer and headless tests run the same scenes and inspect intermediate rendering results. Its first target is Vulkan 1.4 on Windows.

Design decisions, acceptance criteria and recorded results live in the [Origo design documents](https://github.com/airiness/gglab-origo-docs). The [sandbox README](apps/sandbox/README.md) describes how to run the current checks.

## Build on Windows

Install Visual Studio with the x64 C++ tools and C++ CMake tools, and a Vulkan
1.4 SDK. Double-click [open-vs.bat](open-vs.bat) to generate
`build/windows-vs2026-x64/Origo.slnx` and open it in VS 2026. For VS 2022, run
`.\open-vs.bat windows-x64` to generate and open `build/windows-x64/Origo.sln`.
Each solution contains all three configurations.

The launcher uses the selected Visual Studio installation's CMake. It honors a
compatible `VULKAN_SDK`, then looks for a compatible SDK alongside the selected
SDK and under `%SystemDrive%\VulkanSDK`. For manual configuration, set
`VULKAN_SDK` before starting CMake or Visual Studio.

The sandbox fetches the SHA-256-pinned nlohmann/json v3.12.0 release at first
configure. For an offline build, pass
`-DFETCHCONTENT_SOURCE_DIR_NLOHMANN_JSON=<local-v3.12.0-source-directory>` to
CMake. A parent project can also provide the v3.12.0
`nlohmann_json::nlohmann_json` target.

### Command line

From the repository root, VS 2026 needs CMake 4.2 or newer. If `cmake --version`
on PATH is older, use the `cmake.exe` under
`Common7/IDE/CommonExtensions/Microsoft/CMake/CMake/bin/` in the VS 2026
installation. VS 2022 needs CMake 3.24 or newer.

```powershell
cmake --preset windows-vs2026-x64
cmake --build --preset vs2026-develop
```

```powershell
cmake --preset windows-x64
cmake --build --preset develop
```

Executables go to a folder named after the configuration, for example
`build/windows-vs2026-x64/Develop/origo-sandbox.exe`. In the solution toolbar,
choose the configuration by its CMake name.

| Configuration | Use | VS 2022 build preset | VS 2026 build preset |
|---|---|---|---|
| `Debug` | Debugging | `debug` | `vs2026-debug` |
| `Develop` | Optimized code with debug symbols; the default for the test runners | `develop` | `vs2026-develop` |
| `Release` | Optimized code | `release` | `vs2026-release` |
