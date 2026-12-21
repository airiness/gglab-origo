# RHI tests

The test programs in this folder check the public RHI against a fake backend,
Vulkan and D3D12. Top-level builds register the shared tests and the tests for
the enabled backends with CTest. `origo-rhi-backends` runs in dual-backend
builds to check both backends in one process. See [Running Origo checks](../../../TESTING.md)
for the build, Core and Extended selections and acceptance recipes.

## Registered tests

- **Shared contracts, no GPU.** `origo-rhi-contract-*` drive the shared queue,
  retirement and swapchain fault contracts through a fake backend.
  `ctest -R 'origo-rhi-contract-(.*bindless|dispatch-|pipeline-)'` selects
  the descriptor, dispatch and pipeline contracts. Bindless batches use public
  `Dispatch` calls. `bindless-close-failure` checks failed command close and
  failed reset on cancellation in separate recordings.
  `origo-rhi-vulkan-classification` and `origo-rhi-d3d12-classification` check
  how each backend classifies native results. The Vulkan test also checks the
  exact bindless layout budget and diagnostics for exceeding the combined
  stage or pool limit, even when GPU probes are disabled.
  `origo-rhi-adapter-selection` checks the shared adapter selection.
- **Readback and queues.** `origo-rhi-readback` and `origo-rhi-readback-d3d12`
  run the same resource and retirement checks on each backend. The texture
  transfer tests also check an execution-only discard after a clear, followed
  by a whole-texture upload and readback in the same batch. The D3D12 queue tests
  cover retries after fence wait timeouts and resetting command storage
  while it is still recording. Debug and Develop builds also remove one of two
  devices on the same adapter.
- **Timestamps.** `ctest -R '^origo-rhi-timestamp-'` checks clock arithmetic,
  unsupported queues, page lifetime, submission and read failures with the fake
  backend. The native tests reuse two pages, check adjacent intervals and verify
  the copied bytes with and without timestamps. See [Timestamp checks](#timestamp-checks)
  to select a specific adapter and run the optional density scan.
- **Shader barriers.** `ctest -R shader-barriers` runs the shared rejection cases and
  the enabled native backends. To inspect the native arguments, run
  `origo-rhi-readback-tests --shader-barriers` with the Vulkan API dump layer, or add
  `--d3d12` and inspect the texture group at `ID3D12GraphicsCommandList7::Barrier`.
  Follow one texture from copy destination to shader read, through a same-layout
  barrier and back to copy destination. Each call carries one texture barrier.
- **Swapchains.** These tests create a hidden Win32 window, so run them from a
  Windows desktop session. `origo-rhi-swapchain-*` select a Vulkan
  presentation adapter and cover cancellation, rebuild, object ownership and
  two Vulkan wait fault scenarios, in every build configuration. The retired
  present-fence scenario needs present fences and is skipped otherwise.
  `origo-rhi-d3d12-swapchain-*` cover the same six cancellation scenarios, FIFO
  rebuild, MAILBOX rejection and object ownership, and check their logs through
  the same runner.

Configure with `-DORIGO_DEPLOY_D3D12_DEBUG_LAYER=ON` to deploy the matching
Agility SDK Debug Layer next to the test programs. The D3D12 swapchain tests
then also check the native diagnostic queues, and CTest enables the Debug
Layer for `origo-rhi-texture-transfer-d3d12`. When you run the readback or
queue test programs directly, set `ORIGO_D3D12_DEBUG_LAYER=1` to collect both
native diagnostic queues.

## Validation evidence

### Timestamp checks

Build `origo-rhi-timestamp-tests` with the selected backend. Use the Vulkan
synchronization validation layer or deploy the D3D12 Debug Layer as above. Pass
an exact adapter LUID and a new output directory for each run:

```powershell
python -B src/rhi/tests/run_timestamps.py --exe "$build/Release/origo-rhi-timestamp-tests.exe" `
    --backend vulkan --adapter $luid --output "$build/timestamps-vulkan" --benchmark
```

Omit `--benchmark` for validation alone. The runner requires the requested
adapter and validation evidence; a CTest skip is not a successful run here.
The optional scan then runs three separate processes without the test layers.
Each compares unmarked work with either another unmarked batch or two outer
markers plus 0, 2, 8, 32, 128 or 256 markers before or between the same 256
copies. The GPU interval excludes page reset and tail resolve. The paired host
times include recording, submission, waiting and collection, not page creation
or byte verification. They describe this serial workload, not frame throughput.

`report.json` records device and binary identity, validation, paired host deltas
and GPU percentiles. `block-*.log` contains batch totals in ns and outer GPU
deltas in ticks. Loader diagnostics are in the corresponding `*.stderr.log`.

### Bindless GPU probes

Enable the probe in a Windows x64 build with `-DORIGO_BUILD_BINDLESS_ABI_PROBE=ON`.
Enable `-DORIGO_DEPLOY_D3D12_DEBUG_LAYER=ON` for D3D12 validation and install the
Khronos Vulkan validation layer for the Vulkan run. From the repository root,
build the enabled probe targets and run their CTest entries from that build:

```powershell
cmake --build $build --config Develop --target origo-rhi-vulkan-result-tests origo-rhi-bindless-vulkan-device origo-rhi-bindless-d3d12-device
ctest --test-dir $build -C Develop -V -R '^origo-rhi-(bindless-|vulkan-classification$)'
```

Both `-device` targets consume the containers from
`origo-rhi-bindless-shaders`, which compiles one manifest for the enabled
profiles. Find the containers under `src/rhi/tests/bindless/DeviceShaders` in the build
directory. CTest runs each enabled backend with small and default descriptor
capacities. To select an adapter, run the executable directly with its artifact
path, `--adapter` and a case-sensitive adapter-name substring. Add
`--default-capacity` for the default allocation.
For a direct D3D12 run, set `ORIGO_D3D12_DEBUG_LAYER=1` after deploying the layer.
Exit 77 indicates that no matching hardware adapter meets the probe requirements.

The `-device` targets use `CommandList::Dispatch` for both capacities. They check
mixed reads, boundary sentinels, cross-type slot reuse and gated execution after
the device enters quarantine. The small-capacity run also checks independent
bindings on one list and red/cyan material replacement after submitting or
cancelling the old list. The fixture rejects mismatched or incomplete descriptor
sets before dispatch. For a direct Vulkan `-device` run, enable the Khronos
synchronization validation layer.

Both capacities check the `PipelineStages` draw pixel and compute result.
Vulkan checks the fragment resource limits against each device's actual
descriptor capacity. The small-capacity run checks creation rollback once
and tests retirement with both aligned and one-byte-offset shader views.
It holds submitted work behind a queue gate, rejects new work using retired
handles and verifies one native destruction per pipeline after completion.
The shader sample's `WriteBuffer` cases separately check compute readback for
both variants without a queue gate.

`origo-rhi-bindless-artifact` checks the container keys and compiler rejections.
It uses the locked DXC validator and disassembler for DXIL. Make `spirv-val`
and `spirv-dis` available through `VULKAN_SDK` or `PATH` to check the native
SPIR-V ABI in the same test.

### Swapchain checks

`run_swapchain_checks.py` runs the swapchain scenarios on one adapter under
synchronization validation, and repeats them with the API dump layer when asked:

```powershell
python src/rhi/tests/run_swapchain_checks.py --output build/runs/swapchain --api-dump
```

Add `--backend d3d12` to run the D3D12 cases with the Debug Layer instead of
the Vulkan layers. This needs a build with the deployed Debug Layer. The
default suite runs the cancellation, rebuild and ownership scenarios. Select
the Vulkan wait fault scenarios explicitly with
`--case native-shutdown-device-lost` or `--case native-rebuild-collect-error`.
The runner writes one log per case and a `manifest.json` to a new directory.
It runs the VS 2026 Develop build unless told otherwise. See `--help` to choose
another test program, an adapter or a timeout.

To run one scenario without the runner, for example on a specific D3D12
adapter:

```powershell
./build/windows-vs2026-x64/Develop/origo-rhi-swapchain-tests.exe cancel-acquire-continue --backend d3d12 --adapter luid:<16 hex digits>
```

The runner's own checks run without a GPU:

```powershell
python -m unittest discover -s src/rhi/tests
```
