# RenderGraph mesh indirect probe

Use the Windows x64 [bindless probe build](../../rhi/tests/gpu-probes.md) with
`BUILD_TESTING`, `ORIGO_BUILD_RENDERGRAPH` and `ORIGO_BUILD_BINDLESS_ABI_PROBE` enabled.
The optional target uses the existing bindless shader target for the generated ABI and
both containers. It runs offscreen and requires no surface. The shader target itself
requires a Win32 configuration. A compiler-only configuration still runs the graph
dependency tests.

Supply the two-cube reference directory used by
[`check_mesh_indirect.py`](../../rhi/tests/bindless/check_mesh_indirect.py), including
`scene.bin` and the independent `A`, `B`, `empty` and `full` maps. Pin a mesh-capable
adapter by Vulkan UUID or D3D12 LUID. The probe is manual because both inputs are external.
Run from the repository root with an existing build and an unused output directory.

```powershell
cmake --build $build --config Release --target origo-graph-mesh-tests
if ($LASTEXITCODE) { throw "Build failed" }
$shaders = (Resolve-Path "$build/src/rhi/tests/bindless/DeviceShaders/Release/BindlessProbe").Path
$exe = "$build/Release/origo-graph-mesh-tests.exe"
if (!(Test-Path $exe)) { $exe = "$build/origo-graph-mesh-tests.exe" }
$exe = (Resolve-Path $exe).Path
$scene = (Resolve-Path "$reference/scene.bin").Path
$mode = "work"
Push-Location (New-Item -ItemType Directory -Path "$out/$backend-$mode")
try {
    & $exe $backend $shaders $scene $mode $adapter
    if ($LASTEXITCODE) { throw "Probe did not pass" }
} finally {
    Pop-Location
}
python src/rhi/tests/bindless/check_mesh_indirect.py $reference "$out/$backend-$mode/mesh-results" $mode
if ($LASTEXITCODE) { throw "Result mismatch" }
```

Use `vulkan` and `d3d12` separately. Exit 77 means the requested device was unavailable.
Follow the [layer checks](../../rhi/tests/README.md#validation-evidence) for `work` and
`identities`. Repeat with diagnostics disabled in `color`. Compare all ten RGBA files
against `work` byte for byte. The identity pass adds a marker per consumed face. Only
the first two modes copy statistics and request recorded shader inputs.

The probe initializes the full 192-byte list before updating a prefix in compute. The
mesh shader reads that view. The command reads only bytes [20, 32) of a separate
32-byte argument buffer. The graph checks both producer versions and emitted barriers
on the graphics queue. Physical buffer barriers cover the whole allocation. The CPU
waits for the submitted graph only to check completed results. The stale case keeps
the first A alive and deliberately reads it while generating B. The expected failure
against B must be accompanied by a match against A.

`origo-rendergraph` checks the logical ranges, stale versions, hazard endpoints and
missing dependencies without a device. `origo-rendergraph-execution` checks token and
view rejection on a controlled device before submission. The graph verifies declared
accesses and command bindings. The shader author must still declare all stages and
the actual resource footprint. Use the independent masks to detect a legal binding
to the wrong resource.
