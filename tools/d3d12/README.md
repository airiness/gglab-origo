# Agility SDK deployment and diagnostics

`AgilityExports.cpp` is linked into every executable that deploys the pinned
D3D12 Agility SDK. It exports the SDK version and the `D3D12` folder next to
the executable, where the build copies `D3D12Core.dll`.

CMake takes the Agility SDK package from the global NuGet packages cache when
it is there, otherwise it downloads the SHA-256-pinned package. Builds with
`ORIGO_ENABLE_D3D12=OFF` do not fetch or deploy it.

## External applications

Set the options before adding Origo. Call `origo_deploy_agility_sdk` once for
each Windows executable that should request the pinned runtime. For example,
pass the absolute checkout path as `ORIGO_SOURCE_DIR` to this application.

```cmake
cmake_minimum_required(VERSION 3.24)
project(Offscreen LANGUAGES CXX)
set(ORIGO_ENABLE_D3D12 ON)
set(ORIGO_ENABLE_VULKAN OFF)
set(ORIGO_BUILD_VIEWER OFF)
set(ORIGO_BUILD_HUB OFF)
add_subdirectory("${ORIGO_SOURCE_DIR}" origo EXCLUDE_FROM_ALL)

add_executable(offscreen Main.cpp)
target_link_libraries(offscreen PRIVATE origo::rhi)
origo_deploy_agility_sdk(offscreen)
```

Building the executable checks its own configuration's output directory,
including custom `RUNTIME_OUTPUT_DIRECTORY` settings. A rebuild replaces
missing or different DLLs even when the EXE needs no relink. Targets in
one build tree serialize these checks, so two executables can share an
output directory. Use separate outputs for independent build trees.
When moving an application, keep its `D3D12` directory beside the EXE.
Linking only `origo::rhi` leaves runtime selection to the host.

`ORIGO_DEPLOY_D3D12_DEBUG_LAYER=ON` also deploys `d3d12SDKLayers.dll`.
Switching it off removes the matching layer on the next build of that
directory. A different layer causes an error to avoid deleting an unknown
file. Set `ORIGO_D3D12_DEBUG_LAYER=1` at run time to enable validation.

## External deployment regression

The [consumer](tests/consumer/CMakeLists.txt) checks the SDK header version,
both EXE exports and the adjacent DLLs without creating a GPU device.
From the repository root, use a fresh build directory. Build the separate
output first, then the two targets sharing the default output.

```powershell
$build = "build/tmp/agility-$([guid]::NewGuid().ToString('N').Substring(0, 6))/vs"
cmake -S tools/d3d12/tests/consumer -B $build -G "Visual Studio 18 2026" -A x64 `
    "-DORIGO_SOURCE_DIR=$PWD" -DORIGO_DEPLOY_D3D12_DEBUG_LAYER=ON
cmake --build $build --config Release --target separate
ctest --test-dir $build -C Release -R '^separate$' --output-on-failure --no-tests=error
cmake --build $build --config Release --parallel
ctest --test-dir $build -C Release --output-on-failure --no-tests=error
```

Repeat the last two commands after reconfiguring with the layer off.
For Develop, follow the [first configure instructions](../../TESTING.md#running-origo-checks).

## Diagnostics

With `BUILD_TESTING` and D3D12 enabled, build the RHI readback test and
inspect the requested and loaded SDK versions, the actual `D3D12Core.dll`
path, adapter LUIDs and rejection reasons. This checks basic graphics
support, not presentation or the Viewer's additional binding requirements.

```powershell
cmake --build --preset vs2026-develop --target origo-rhi-readback-tests
.\build\windows-vs2026-x64\Develop\origo-rhi-readback-tests.exe --backend d3d12 --list-adapters
```

The [RHI test guide](../../src/rhi/tests/README.md) describes how to run the
readback and swapchain tests and enable the matching Debug Layer.
