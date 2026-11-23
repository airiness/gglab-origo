# Origo

Origo is an embeddable real-time renderer for experimenting with graphics algorithms. Its design lets an interactive viewer and headless tests run the same scenes and inspect intermediate rendering results. Its first target is Vulkan 1.4 on Windows.

Design decisions, acceptance criteria and recorded results live in the [Origo design documents](https://github.com/airiness/gglab-origo-docs). The [sandbox README](apps/sandbox/README.md) describes how to run the current checks.

## Build on Windows

Install Visual Studio with the x64 C++ tools and C++ CMake tools, and a Vulkan
1.4 SDK. Windows builds also use the pinned D3D12 Agility SDK package.
Double-click [open-vs.bat](open-vs.bat) to generate
`build/windows-vs2026-x64/Origo.slnx` and open it in VS 2026. For VS 2022, run
`.\open-vs.bat windows-x64` to generate and open `build/windows-x64/Origo.sln`.
Each solution contains all three configurations.

Top-level Windows builds with `BUILD_TESTING=ON` use Python 3.8 or newer to
check the swapchain test results. Set `-DBUILD_TESTING=OFF` to disable test
registration and exclude test targets from the default build.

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

## RHI tests

From a Windows desktop session, run the readback and hidden-window tests
through CTest:

```powershell
ctest --test-dir build/windows-vs2026-x64 -C Develop --output-on-failure
```

CTest runs shared RHI fault contracts on a fake backend (`origo-rhi-contract-*`)
and checks Vulkan result classification (`origo-rhi-vulkan-classification`).
These tests run without a GPU. The native cancellation, rebuild, ownership and
Vulkan wait scenarios (`origo-rhi-swapchain-*`) select a presentation adapter and
create a hidden Win32 window. The Vulkan wait scenarios run in all build
configurations. The retired present-fence scenario requires present fences.

The D3D12 entries (`origo-rhi-d3d12-swapchain-*`) exercise the same six
cancellation scenarios, FIFO rebuild, MAILBOX rejection and object ownership,
and check their logs through the same runner. When the build deploys the D3D12
Debug Layer, they also fail on any D3D12 or DXGI InfoQueue message. To select a
specific D3D12 adapter, run
`origo-rhi-swapchain-tests.exe <case> --backend d3d12 --adapter luid:<16 hex digits>`.

The Vulkan and D3D12 readback tests share the same resource and retirement
checks. D3D12 queue tests cover fence result classification, retries after
timeouts and resetting command storage while it is still recording. Debug and Develop also exercise removal of one of two
devices on the same adapter.

To collect synchronization validation and API dump evidence, run the Vulkan
SDK checks on the adapter of your choice:

```powershell
python src/rhi/tests/run_swapchain_checks.py --output build/runs/swapchain --api-dump
```

Use `--test-program` to select another build, `--adapter` for a specific UUID,
or `--case` to run a named scenario. Add `--backend d3d12` to run the D3D12
cases with the Debug Layer instead of the Vulkan layers. `--adapter` then takes
`luid:<16 hex digits>`, and the build needs
`-DORIGO_DEPLOY_D3D12_DEBUG_LAYER=ON`. The default suite runs the cancellation,
rebuild and ownership scenarios offered by the test program. Select the Vulkan
wait fault scenarios with `--case native-shutdown-device-lost` or
`--case native-rebuild-collect-error`. The runner writes one log per case and a
`manifest.json`. Run `python -m unittest discover -s src/rhi/tests` for the
runner's CPU-only checks.

### D3D12 capability probe

Enable the Windows probe to check the pinned Agility SDK against the machine's
hardware adapters:

```powershell
cmake --preset windows-vs2026-x64 -DORIGO_BUILD_D3D12_CAPABILITY_PROBE=ON
cmake --build --preset vs2026-develop --target origo-d3d12-capability-probe
./build/windows-vs2026-x64/Develop/origo-d3d12-capability-probe.exe
```

CMake uses the matching NuGet package from the global packages cache when
available, otherwise it downloads the SHA-256-pinned package. The probe reports
the actual D3D12 runtime, the adapter LUIDs, and the results of the Enhanced
Barriers, RGBA8 and readback checks with the D3D12 and DXGI debug layers active.
Configure with `-DORIGO_DEPLOY_D3D12_DEBUG_LAYER=ON` to deploy the matching
debug layer alongside the sandbox and D3D12 tests. Set
`ORIGO_D3D12_DEBUG_LAYER=1` when running the readback and fence-wait checks
directly to collect both native diagnostic queues.
