# Agility SDK deployment and diagnostics

`AgilityExports.cpp` is linked into every executable that deploys the pinned
D3D12 Agility SDK. It exports the SDK version and the `D3D12` folder next to
the executable, where the build copies `D3D12Core.dll`.

CMake takes the Agility SDK package from the global NuGet packages cache when
it is there, otherwise it downloads the SHA-256-pinned package. Builds with
`ORIGO_ENABLE_D3D12=OFF` do not fetch or deploy it.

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
