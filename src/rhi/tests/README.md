# RHI tests

The test programs in this folder check the public RHI against a fake backend,
Vulkan and D3D12. Top-level builds register the shared tests and the tests for
the enabled backends with CTest. `origo-rhi-backends` runs in dual-backend
builds to check both backends in one process. See [Running Origo checks](../../../TESTING.md)
for the build, Core and Extended selections and acceptance recipes.

## Registered tests

- **Shared contracts, no GPU.** `origo-rhi-contract-*` drive the shared queue,
  retirement and swapchain fault contracts through a fake backend.
  On Windows, `ctest -R '^origo-rhi-contract-window-present-modes$'` checks
  that unknown modes never reach the backend, a rejected request is not
  retried, and FIFO (the default), MAILBOX and IMMEDIATE survive a rebuild.
  This checks mode propagation, not native support for those modes.
  `origo-rhi-vulkan-presentation` uses controlled Vulkan calls in a separate
  test executable. It checks surface modes with and without enabled present
  fences, probe errors, support lost on rebuild, and retirement when the
  first generation's present fence completes after the second's.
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
- **Offscreen recipes.** `origo-rhi-recipe-reader` checks the file and diagnostic
  contracts on the CPU. `origo-rhi-clear-<backend>` captures and reopens two
  frames. Extended adds `origo-rhi-adapters-<backend>` and
  `origo-rhi-clear-padded-<backend>` with 256-byte row alignment. The padded
  D3D12 test requires Debug Layer evidence when that layer is deployed.
- **DrawTriangle.** With matching shader profiles, Core checks the manual path
  or compares both paths in `origo-rendergraph-triangle-<backend>`. Extended
  covers isolated deployments and GPU timing. See [DrawTriangle and graph timing](#drawtriangle-and-graph-timing).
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
  and IMMEDIATE rebuilds, MAILBOX rejection and object ownership. The CPU-only
  `origo-rhi-d3d12-presentation` checks the DXGI capability query and creation
  arguments with controlled COM results, including an unsupported feature, a
  failed query and device removal.
- **Window lifecycle.** `origo-rhi-window-clear-<backend>` and
  `origo-rhi-window-triangle-<backend>` drive a Win32 window on a temporary
  desktop without switching the input desktop. See
  [Win32 lifecycle and settlement](#win32-lifecycle-and-settlement) for desktop
  pixel checks and native traces.

Configure with `-DORIGO_DEPLOY_D3D12_DEBUG_LAYER=ON` to deploy the matching
Agility SDK Debug Layer next to the test programs. The D3D12 swapchain tests
then also check the native diagnostic queues, and CTest enables the Debug
Layer for `origo-rhi-texture-transfer-d3d12`. When you run the readback or
queue test programs directly, set `ORIGO_D3D12_DEBUG_LAYER=1` to collect both
native diagnostic queues.

## Validation evidence

### Offscreen recipes

Build `origo-rhi-readback-tests`. This path requires neither an application,
shader compilation nor RenderGraph. From the repository
root, use a fresh output directory for each run. For example, in PowerShell:

```powershell
$exe = "$build/$config/origo-rhi-readback-tests.exe"
$runner = "src/rhi/tests/run_clear_recipe.py"
& $exe --backend vulkan --list-adapters
& $exe --backend d3d12 --list-adapters
# Replace this value with the unique LUID printed for the desired adapter.
$gpu = "luid:0011223344556677"
foreach ($api in "vulkan", "d3d12") {
    $run = "$build/clear-$api"
    python -B $runner --exe $exe --backend $api --adapter $gpu --row-alignment 256 `
        --strict-validation --output $run
    python -B $runner --verify $run --strict-validation
}
```

Use only built backends. Basic enumeration checks graphics requirements without
a surface or Bindless request. The capture selects the first usable device on
Auto; omit `--adapter` to use it. An explicit UUID (Vulkan) or LUID must identify
one candidate, including rejected candidates in the uniqueness check. Compare
backends on the same single-node Windows adapter only when the LUID is unique
on both lists during the same boot. On Linux, use the Vulkan executable without
the `.exe` suffix and select by UUID.

The native `--capture-clears R G B A R G B A` option takes eight normalized
channels. The Python runner passes the clears from `recipes/red-cyan.json`,
checks each actual graphics completion point, and exports both 7×5 RGBA8
readbacks as `uint8[5,7,4]` NPY files. `--row-alignment` maps to the native
`--readback-row-alignment`; omit it for the backend default. D3D12 also uses
a nonzero placed-footprint offset. Keep `manifest.json`, both arrays and
`loader.log` or `d3d12.log` together. The first mismatch includes the frame,
pixel coordinates, expected and observed RGBA.

`--strict-validation` requires Khronos synchronization validation or the
deployed D3D12 Debug Layer with probe, device and DXGI queue reports. A normal
capture cannot satisfy a strict request. Verification rechecks recorded strict
evidence even if the flag is omitted. The automatic CTest runs use temporary
directories. Only `--ctest` can return 77, on a confirmed lack of a suitable
automatic selection. Explicit selections, unavailable backends, unconfirmed
teardown and child failures fail the run. Success returns 0, run or file
errors return 1, and invalid CLI arguments return 2.

`--verify` reads manifest versions 1–3 without an executable, GPU, SDK or
NumPy. It accepts historical Sandbox captures. Keep the exact recipe bytes
that produced the digest; supply `--recipe` for an early `step0-clear/v1`
file or for DrawTriangle. For example:

```powershell
python -B $runner --verify "$archive/triangle" `
    --recipe src/rhi/tests/recipes/draw-triangle.json --execution graph
```

Use `--execution manual` for a handwritten triangle.

### DrawTriangle and graph timing

Enable `BUILD_TESTING`. Supply a compatible `ORIGO_SHADERC_EXECUTABLE` or set
`ORIGO_BUILD_SHADERC=ON` on Windows x64. The CPU recipe reader is registered
even without a compiler in native RHI test builds. The program manifest lives in
`src/rhi/tests/triangle/shaders/programs.json`. For standalone deployment
checks with `--shaderc`, pass this path as `--manifest` as well.
Each backend needs its matching profile:
`spirv_1_6` for Vulkan on Windows or Linux, `sm_6_6` for D3D12 on Windows.

Build `origo-rhi-triangle-tests` for the handwritten submission. With
`ORIGO_BUILD_RENDERGRAPH=ON`, also build `origo-rendergraph-triangle-tests`.
The two executables use the same deployed `shaders/ToolchainSample/DrawTriangle.orsc`.
Build `origo-rhi-readback-tests` for the independent clear in deployment checks.

```powershell
ctest @tests -R '^origo-(rhi-triangle-|rendergraph-(triangle-|gpu-timing-))'
ctest @tests -R '^origo-rendergraph-gpu-timing-vulkan$'
```

With the graph disabled, Core registers `origo-rhi-triangle-<backend>`.
With it enabled, one combined check runs both programs through PATH from
separate working directories. Each process draws three vertices over a black
7×5 RGBA8 target. Its first graphics submission must complete at value 1.
All 35 pixels must match `[0, 128, 255, 255]` with tolerance 1 on green only.
After checking the backend, device identity and copy footprint, the runner
compares every channel exactly and reports the first differing coordinate.
The recorded graph must transition the color target from Undefined to
ColorAttachment to CopySource and make the copied buffer visible to HostRead.

To keep evidence, use fresh output directories. Set `$gpu` as in
[Offscreen recipes](#offscreen-recipes). Omit `--graph` on the first capture
for a manual-only run. Check its `manual` subdirectory with
`run_clear_recipe.py --verify` and the triangle recipe as shown above.

```powershell
$triangle = "src/rhi/tests/run_triangle.py"
$manual = "$build/$config/origo-rhi-triangle-tests.exe"
$graph = "$build/$config/origo-rendergraph-triangle-tests.exe"
foreach ($api in "vulkan", "d3d12") {
    $capture = @("--backend", $api, "--adapter", $gpu, "--strict-validation")
    $pair = "$build/triangle-$api"
    python -B $triangle @capture --manual $manual --graph $graph --output $pair
    python -B $triangle --verify $pair --strict-validation
    python -B $triangle @capture --graph $graph --timing --output "$pair-timing"
    python -B $triangle --verify "$pair-timing" --timing --strict-validation
}
```

`--verify` reopens `manual` and `graph`, or `off`, `graph`, `draw` and `all`
with `--timing`. Keep each directory's manifest, NPY and native log together.
Timing adds zero, two, four or six markers: none, the graph, then DrawTriangle,
then ReadColor. The runner compares the device, graph, barriers, submission,
layout and pixels across modes. It checks the queue clock and recomputes
each interval from raw ticks, including valid-bit wrap and the recorded upper
bound. Durations can differ across runs. Repeat with `ORIGO_ENABLE_PROFILING=OFF`
to exercise GPU timing independently of CPU instrumentation.

`origo-rhi-triangle-deployment-<backend>` moves the valid shader into the
working directory as a decoy. It checks missing and truncated files for each
executable and runs a clear without a shader. When both profiles are configured,
it also builds a valid container containing only the other profile. A build
with one usable backend must reject the other backend before opening the file.
`origo-rhi-triangle-reader` exercises the pixel and timing failure cases on the CPU.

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
The Shader module's `WriteBuffer` cases separately check compute readback for
both variants without a queue gate.

`origo-rhi-bindless-artifact` checks the container keys and compiler rejections.
It uses the locked DXC validator and disassembler for DXIL. Make `spirv-val`
and `spirv-dis` available through `VULKAN_SDK` or `PATH` to check the native
SPIR-V ABI in the same test.

### Win32 lifecycle and settlement

Build `origo-rhi-swapchain-tests` for clear. Add `origo-rhi-triangle-tests`
for the sample draw, with the [matching shader profile](#drawtriangle-and-graph-timing).
Neither needs an application or RenderGraph. Each program accepts
`--window --backend vulkan|d3d12 [--adapter ID]` and exits on Escape or a close
request. The clear starts red and switches to cyan on restore.

Run the background checks from the repository root. Use a fresh output
directory for each run. The default programs are in `build/windows-vs2026-x64/Develop`;
override `--test-program` with the corresponding executable for other builds.
Pin a Vulkan UUID or D3D12 `luid:<16 hex digits>` with `--adapter` for qualification.
On selection failure the host lists the detected adapters and their rejection
reasons. A pinned request cannot fall back to a different adapter.

```powershell
$runner = "src/rhi/tests/run_window_checks.py"
python $runner --output build/runs/clear-vk --api-dump
python $runner --output build/runs/draw-vk --api-dump --draw-triangle
python $runner --output build/runs/clear-dx --backend d3d12
python $runner --output build/runs/draw-dx --backend d3d12 --draw-triangle
```

The runner and host join a temporary Win32 desktop by default. If either
cannot attach, the check stops. The window stays off the input desktop.
The manifest records `desktop-pixels` under `notRun` for these checks.

For visible pixel acceptance, repeat with `--desktop-pixels` and fresh output
directories. Keep the desktop unlocked and run one check at a time. The runner
raises the window on the current desktop without activating it and samples the
composed desktop at five interior points and near the bottom-right edge.

`resize-minimize-restore`
resizes before minimizing, restores, resizes twice more and sends Escape.
`close-minimized` sends `WM_CLOSE` while minimized. Use `--case` to isolate one.
Check `manifest.json` and the logs for the adapter, driver, layer evidence,
client sizes, samples, frame identities, pipeline reuse and generation releases.
Vulkan runs synchronization validation and, with `--api-dump`, a separate trace
of acquisition, command pools, recording, submission, presentation and retirement.
D3D12 requires the deployed Debug Layer and checks the DXGI release order.

The Extended CTest entries run both sequences on a temporary desktop, check
the host logs and enable the D3D12 Debug Layer when deployed. They leave
visible pixels and Vulkan layer evidence to the commands above. Core runs
`origo-rhi-window-logs` and
`origo-rhi-contract-window-host-settlement` without a GPU. The latter drives
the same hand-written frame through failed Begin, rejected submission, return
and presentation retries.

For graph or host changes, include `origo-rendergraph-execution`,
`origo-viewer-window-settlement`, `origo-hub-frame` and
`origo-viewer-offscreen-settlement` in builds that provide them. The last
test also runs with the Viewer window disabled. For changes to cancellation,
host shutdown or timeout policy, run the Extended
`origo-viewer-offscreen-cancel-timeout` as well. It requires a controlled
child exit with a protected pending batch and the cancellation diagnostic.
An outer timeout, an unwound batch, a crash or ordinary success fails the check.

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

To check IMMEDIATE on a specific Vulkan adapter, use the UUID reported by
that build, for example:

```powershell
python src/rhi/tests/run_swapchain_checks.py --case rebuild-chain-immediate --adapter <uuid> --api-dump --output build/runs/immediate
```

The test resizes a hidden Win32 window twice. Each generation must use
IMMEDIATE on the same device and surface. The API dump checks the native
mode, predecessor, extent and per-present fence waits before reuse or
destruction. The first two generations must retire by their own fences.
A test-only observer records complete surface mode queries and native
creation attempts after adapter selection. If the device lacks enabled
present fences or the surface lacks IMMEDIATE, the runner requires the
corresponding creation diagnostic, child exit 3 and no window work. The
manifest reports `immediateRejected: true` with a reason and zero frames;
this is not evidence of successful presentation. A query or shutdown
failure is not an expected rejection.

For the DXGI comparison, deploy the Debug Layer and use the same adapter
for both chains:

```powershell
python src/rhi/tests/run_swapchain_checks.py --backend d3d12 --case rebuild-chain-fifo --case rebuild-chain-immediate --case rebuild-chain-mailbox --output build/runs/dxgi
```

Add `--adapter luid:<16 hex digits>` to pin the device. A test-only COM
observer forwards calls to the selected device's factory and swapchain.
The reader checks the arguments in `dxgiCalls` against each generation,
acquisition, present and queue-tail release. FIFO must skip the tearing
query and present with `(1, 0)`. IMMEDIATE requires a positive tearing
query, `DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING` at creation and both resizes,
and `(0, DXGI_PRESENT_ALLOW_TEARING)` on every present. A negative query
requires the matching creation error, exit 3 and zero frames, as above.
MAILBOX must fail before the query. None of these checks measures scanout.

To run one scenario without the runner, for example on a specific D3D12
adapter:

```powershell
./build/windows-vs2026-x64/Develop/origo-rhi-swapchain-tests.exe cancel-acquire-continue --backend d3d12 --adapter luid:<16 hex digits>
```

The runner's own checks run without a GPU:

```powershell
python -m unittest discover -s src/rhi/tests
```
