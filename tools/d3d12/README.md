# D3D12 tools

`AgilityExports.cpp` is linked into every executable that deploys the pinned
D3D12 Agility SDK. It exports the SDK version and the `D3D12` folder next to
the executable, where the build copies `D3D12Core.dll`.

## Capability probe

The probe checks the pinned Agility SDK against the machine's hardware
adapters. It can be enabled independently of the D3D12 RHI backend. Enable it
at configure time and build it explicitly.

```powershell
cmake --preset windows-vs2026-x64 -DORIGO_BUILD_D3D12_CAPABILITY_PROBE=ON
cmake --build --preset vs2026-develop --target origo-d3d12-capability-probe
./build/windows-vs2026-x64/Develop/origo-d3d12-capability-probe.exe
```

It reports the actual D3D12 runtime, the adapter LUIDs, and the results of the
Enhanced Barriers, RGBA8 and readback checks with the D3D12 and DXGI debug
layers active.

CMake takes the Agility SDK package from the global NuGet packages cache when
it is there, otherwise it downloads the SHA-256-pinned package.
