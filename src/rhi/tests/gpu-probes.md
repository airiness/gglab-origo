# RHI GPU probes

Use the [test build](README.md#build-and-run) for CTest. For direct runs,
follow [validation and device setup](README.md#validation-evidence).

## Timestamp checks

Build `origo-rhi-timestamp-contract-tests` and `origo-rhi-timestamp-tests`.
The first command uses a fake backend. The second runs on the enabled GPUs.

```powershell
ctest @tests -R '^origo-rhi-timestamp-(arithmetic|unsupported|lifecycle|retirement|failures|terminal)$'
ctest @tests -R '^origo-rhi-timestamp-(vulkan|d3d12)$'
```

The contracts check clock arithmetic, unsupported queues, page lifetime and
submission and read failures. Native tests reuse two pages, check adjacent
intervals and compare copied bytes with and without timestamps.

### Measure marker overhead

Use the device **LUID** for either backend. The runner requires validation
evidence. Omit `--benchmark` for validation alone.

```powershell
cmake --build $build --config Release --target origo-rhi-timestamp-tests
if ($LASTEXITCODE) { throw "Timestamp build failed" }
$luid = $adapter
if ($backend -eq "vulkan") { $luid = "luid:" + (Read-Host "Device LUID (16 hex digits)") }
if ($luid -notmatch '^luid:[0-9a-f]{16}$') { throw "Invalid LUID" }
python -B src/rhi/tests/run_timestamps.py --exe "$build/Release/origo-rhi-timestamp-tests.exe" `
    --backend $backend --adapter $luid --output "$out/timestamps" --benchmark
```

After validation three processes run without test layers. Each compares
256 unmarked copies with the same batch unmarked or with two outer markers
and 0, 2, 8, 32, 128 or 256 inner markers clustered before the copies or
spread between them.

| Evidence | Interpretation |
|---|---|
| `report.json` | Device and binary identity, validation evidence, paired host deltas and GPU percentiles |
| `block-*.log` | Batch totals in nanoseconds and outer GPU deltas in ticks |
| `validation.log` and `*.stderr.log` | Validation output and loader diagnostics |

GPU intervals exclude page reset and tail resolve. Host times cover recording,
submission, waiting and collection, excluding page creation and byte checks.
Interpret these as serial batch timings.

## Bindless GPU probes

Shared contracts use public `CommandList::Dispatch` calls. `bindless-close-failure`
checks failed command close and failed reset on cancellation in separate recordings.

```powershell
ctest @tests -R '^origo-rhi-contract-(.*bindless|dispatch-|pipeline-)'
```

For Windows x64 probes, set `-DORIGO_BUILD_BINDLESS_ABI_PROBE=ON`. Build all
targets for the filter below. The device targets are `origo-rhi-bindless-vulkan-device`
and `origo-rhi-bindless-d3d12-device`.

```powershell
ctest @tests -V -R '^origo-rhi-(bindless-|vulkan-classification$)'
```

| Check | What to verify |
|---|---|
| `origo-rhi-vulkan-classification` | Exact layout budget and diagnostics for combined stage and pool limits. Runs even with probes disabled. |
| `origo-rhi-bindless-artifact` | Container keys and compiler rejections. DXIL uses the locked DXC validator and disassembler. Put `spirv-val` and `spirv-dis` on `PATH` or under `VULKAN_SDK` for native SPIR-V ABI checks. |
| Both capacities | Mixed reads, boundary sentinels, cross-type slot reuse, gated execution after quarantine, and the `PipelineStages` draw pixel and compute result. Vulkan also checks fragment limits against actual capacity. |
| Small capacity | Independent bindings on one list, red/cyan material replacement after submission or cancellation, and rejection of mismatched or incomplete descriptor sets before dispatch. |

The small case checks creation rollback and retirement with aligned and
one-byte-offset shader views. While a queue gate holds submitted work, retired
handles must reject new work. Expect one native destruction per pipeline after
completion. [Shader tests](../../shader/tests/README.md#compute-readback) cover
both `WriteBuffer` variants without a gate.

### Create mesh pipelines on a specific adapter

Use the bindless test build above. Supply a trusted single-variant mesh + fragment
container built with the matching shader compiler, bindless strategy and target.
Select only the mesh and fragment entries in its manifest. Pin the device by
UUID or LUID using the [adapter selection instructions](README.md#select-an-adapter).

~~~powershell
$probe = "$bin/origo-rhi-bindless-$backend-device.exe"
$stages = "$build/src/rhi/tests/bindless/DeviceShaders/$config/BindlessProbe/PipelineStages.orsc"
$mesh = Read-Host "Path to the mesh program (.orsc)"
& $probe $stages --mesh-pipeline $mesh --adapter $adapter
if ($LASTEXITCODE) { throw "Mesh pipeline check did not pass" }
~~~

Run with validation, then with the test layers disabled. The probe first requests
excessive sampler capacity with and without `BindlessDesc::meshShader`. Both
queries must reject the same adapter for the same reasons. Only the mesh query
must report its confirmed mesh limits. The probe restores the sampler count,
compares all mesh limits and creates two offscreen devices on that adapter.
The first omits the request and must reject mesh creation. Both must create
vertex and compute pipelines. The second must reject incompatible stages and
excessive group and output sizes, then create and release two mesh pipelines.
This checks pipeline creation only. No mesh work is submitted.

### Draw one GPU-generated mesh record

Use the same build, adapter and stages. Supply the two-cube fixture as an 800-byte
little-endian scene and independent 64 by 64 reference masks. The scene starts
with two uint4 records (slot 691 or 184, zero, generation 1, geometry generation
1), followed by six faces per object, four clip-space float4 positions per face.
The checker reads A.map, B.map, full.map and empty.map as row-major ASCII from
the top left. R is red, B is blue and ? excludes a silhouette pixel.

Run each mode in a fresh directory. The executable saves raw readbacks under
mesh-results. Run the checker to verify the expected output, including the
intentional stale binding. Use validation for the first two modes. Disable
validation and API logging for the final color-only control.

~~~powershell
$checker = (Resolve-Path src/rhi/tests/bindless/check_mesh_indirect.py).Path
$reference = (Resolve-Path (Read-Host "Fixture directory")).Path
$probe = (Resolve-Path $probe).Path
$stages = (Resolve-Path $stages).Path
# Choose indirect/work, identities/identities or color/color.
$mode = "indirect"
$check = "work"
Push-Location (New-Item -ItemType Directory (Read-Host "Fresh output directory"))
try {
    & $probe $stages "--mesh-$mode" "$reference/scene.bin" --adapter $adapter
    if ($LASTEXITCODE) { throw "Mesh execution failed" }
    python $checker $reference mesh-results $check
    if ($LASTEXITCODE) { throw "Mesh readback failed" }
} finally {
    Pop-Location
}
~~~

A single compute invocation emits a stable prefix of at most twelve 16-byte
items (slot, face, instance generation, geometry generation). The separate
32-byte buffer holds requested, emitted, dropped and overflow words followed by
an ignored count word. DrawMeshIndirect reads exactly one 12-byte XYZ record at
byte 20. It needs a live GPU-only IndirectArgument buffer and 4-byte alignment.
Keep the argument buffer out of the draw's shader bindings. Order both buffers
after ComputeShader / ShaderReadWrite. Use MeshShader / ShaderRead for the list
and DrawIndirect / IndirectArgumentRead for the arguments. The producer bounds
X by storage, capacity and the enabled mesh grid limits. Y and Z stay at one.
No CPU readback selects the draw. No count-buffer capability is required.

A and AOne must paint the same cube despite count words zero and one. Empty
retains drawable A data but X is zero. Stale emits B while deliberately binding
the saved A list. B2 restores the current list. Overflow and a reduced grid
budget keep only A, then restore must match full. Identity mode encodes the slot
and face of each validated group in the top row. Color mode omits these markers,
queue gating and all list and argument readbacks. Compare the unmarked images
byte for byte with the work run.

Use `origo-rhi-contract-pipeline-mesh` for the independent CPU cases. For
combined presentation coverage, separately verify the surface queue,
swapchain retirement features, mutable descriptors and mesh support on the
same logical device. The offscreen probe does not exercise that combination.

### Select a probe by device name

`origo-rhi-bindless-shaders` compiles one manifest for the enabled profiles.
For direct runs, enable Vulkan synchronization validation or set
`ORIGO_D3D12_DEBUG_LAYER=1` with the deployed layer. Match a **case-sensitive
name substring** and check the reported device. Exit 77 means no match qualified.

```powershell
$probe = "$bin/origo-rhi-bindless-$backend-device.exe"
$shader = "$build/src/rhi/tests/bindless/DeviceShaders/$config/BindlessProbe/ReadBindings.orsc"
$nameFilter = Read-Host "Unique part of the adapter name"
if (!$nameFilter) { throw "Choose an adapter" }
& $probe $shader --adapter $nameFilter
if ($LASTEXITCODE) { throw "Small capacity did not pass" }
& $probe $shader --adapter $nameFilter --default-capacity
```

## Shader barriers

```powershell
ctest @tests -R 'shader-barriers'
```

This selects shared rejection cases and enabled native backends. To inspect
native arguments, run `origo-rhi-readback-tests --shader-barriers` with the
Vulkan API dump layer, or add `--d3d12` and inspect the texture group at
`ID3D12GraphicsCommandList7::Barrier`. Follow one texture from copy destination
to shader read, through a same-layout barrier and back to copy destination.
Each call must carry one texture barrier.
