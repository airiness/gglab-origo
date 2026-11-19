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

## Step 0 offscreen initialization

Run the sandbox without arguments to select an adapter and create a headless
logical device and graphics queue. Automatic selection tries discrete GPUs,
then integrated GPUs, then other devices. Within each group it sorts by UUID.
Use an exact UUID from the inventory to repeat a run on the same adapter.

```powershell
$sandbox = './build/windows-vs2026-x64/Develop/origo-sandbox.exe'
& $sandbox --list-adapters
& $sandbox
$first = & $sandbox --list-adapters | Select-String '^Device UUID: (.+)$' | Select-Object -First 1
& $sandbox --adapter $first.Matches[0].Groups[1].Value
```

Pass any inventoried UUID in 8-4-4-4-12 hexadecimal form. The report
lists candidates and rejection reasons, followed on success by the selected
device, driver, queue family and target format. The device enables timeline
semaphores, synchronization2 and dynamic rendering. Initialization checks the
7×5 single-sample RGBA8 color-attachment/transfer-source image format and
matches a transfer-destination buffer's memory requirements to a host-visible
memory type. This milestone ends when the host obtains the graphics queue.

An unknown or ineligible UUID exits with code 1. For a negative smoke test,
pass `--adapter 00000000-0000-0000-0000-000000000000` after confirming that
UUID is absent from the inventory. A malformed UUID exits with code 2.

## Adapter inventory

`--list-adapters` uses the installed Vulkan loader and drivers. It reports the
loader version and each physical device's name, UUID, API version, raw driver
version and first graphics-capable queue family. An empty inventory has count
zero. The command exits with 0 on successful enumeration, 1 on a Vulkan
initialization or enumeration error, and 2 on invalid arguments.
