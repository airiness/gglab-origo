# Origo sandbox

Install Visual Studio with the x64 C++ tools and C++ CMake tools, and a Vulkan
1.4 SDK. Double-click [open-vs.bat](../../open-vs.bat) in the repository root
to generate `build/windows-vs2026-x64/Origo.slnx` and open it in VS 2026.
For VS 2022, run `.\open-vs.bat windows-x64` to generate and open
`build/windows-x64/Origo.sln`. Each solution contains all three configurations.

The launcher uses the selected Visual Studio installation's CMake. It honors a
compatible `VULKAN_SDK`, then looks for a compatible SDK alongside the selected
SDK and under `%SystemDrive%\VulkanSDK`. For manual configuration, set
`VULKAN_SDK` before starting CMake or Visual Studio.

In the solution toolbar, choose the configuration by its CMake name. On the
command line, pass the ID for your toolchain to `cmake --build --preset`.

| Build preset label | Solution configuration | VS 2022 CLI ID | VS 2026 CLI ID |
|---|---|---|---|
| `debug` | `Debug` | `debug` | `vs2026-debug` |
| `develop` | `Develop` | `develop` | `vs2026-develop` |
| `release` | `Release` | `release` | `vs2026-release` |

## Visual Studio 2026

With `Origo.slnx` open, select **Debug | x64**. Press **Ctrl+Shift+B** to build
the solution or **F5** to build and debug. The default startup project is
**origo-sandbox**, with `--list-adapters` as its debugger argument. Use
**Ctrl+F5** to run without the debugger and read the adapter list in the console.

To run the same Debug build from PowerShell, use CMake 4.2 or newer. If
`cmake --version` on PATH is older, use the `cmake.exe` under
`Common7/IDE/CommonExtensions/Microsoft/CMake/CMake/bin/` in the VS 2026 installation.

```powershell
cmake --preset windows-vs2026-x64
cmake --build --preset vs2026-debug
./build/windows-vs2026-x64/Debug/origo-sandbox.exe --list-adapters
```

## Visual Studio 2022

Use CMake 3.24 or newer from the repository root.

```powershell
cmake --preset windows-x64
cmake --build --preset debug
./build/windows-x64/Debug/origo-sandbox.exe --list-adapters
```

The `release` preset writes to `Release/` in the same build directory.
For optimized code with debug symbols, use `cmake --build --preset develop`
and run the executable under `Develop/`.

## Adapter inventory

`--list-adapters` uses the installed Vulkan loader and drivers. It reports the
loader version and each physical device's name, UUID, API version, raw driver
version and first graphics-capable queue family. An empty inventory has count
zero. The command exits with 0 on successful enumeration, 1 on a Vulkan
initialization or enumeration error, and 2 on invalid arguments.
