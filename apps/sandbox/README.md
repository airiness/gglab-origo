# Origo sandbox

This standalone comparison application is off by default. Hub and the solution
filters no longer launch it. Use the [replacement checks](../../TESTING.md#replacing-sandbox-commands)
for new runs. To reproduce an old run, configure a separate directory with
`-DORIGO_BUILD_SANDBOX=ON`, build `origo-sandbox` and substitute that directory
in the examples below. The executable opens the menu in overlay-enabled builds
and the clear-color window in minimal builds.

## Command line

| Arguments | Effect |
|---|---|
| `--help` or `-h` | Use on its own to show the command-line options and the backends in this build. |
| `--list-adapters` | List the selected runtime, GPU identities, backend capabilities and adapter rejection reasons. |
| No action argument | On Windows, render red for about one second, then cyan until the window is closed. |
| `--background` | Open the window without activating it. |
| `--capture-clears R G B A R G B A` | Clear the 7×5 RGBA8 target to two colors in turn and print both readbacks for the recipe runner. Channels are in [0, 1]. |
| `--graph-overlay` | Open the interactive case menu in overlay-enabled Windows builds. |
| `--profile-diagnostics` | Log Sandbox profiler events for the interactive window check. Requires `--graph-overlay` and profiling. |
| `--draw-triangle` | Present the shader sample in a window. |
| `--capture-triangle` | Draw the shader sample to the 7×5 RGBA8 target and print the readback. |
| `--gpu-timing graph\|draw\|all` | With `--capture-triangle --execution graph`, report the whole graph alone, with the draw body, or with both pass bodies. Omit for no timestamps. |

The triangle commands require `ORIGO_BUILD_SHADER_SAMPLE` and a shader profile
for the selected backend: `spirv_1_6` for Vulkan or `sm_6_6` for D3D12. See
`--help` for the backends that can draw the triangle. If the default backend
has no matching shader, select a supported one with `--backend`. Clear commands
do not need either profile.

On Windows and Linux, the sandbox loads its selected configuration's
`shaders/ToolchainSample/DrawTriangle.orsc` relative to the executable's directory,
even when launched from `PATH` with a different working directory.

The sandbox defaults to Vulkan when it is enabled and to D3D12 in a D3D12-only
build. Use `--backend vulkan` or `--backend d3d12` to select a backend explicitly.
Add `--adapter luid:<16 hex digits>` to select a GPU
by its LUID for the current Windows boot, or `--adapter <uuid>` for a Vulkan
device UUID. Without an explicit request, the sandbox tries discrete GPUs,
then integrated GPUs, then other devices. It sorts each group by Vulkan UUID
or D3D12 LUID.

The exit code is 0 on success, 1 on a backend error, a failed check or an
unknown or ineligible adapter, and 2 on invalid arguments (including selecting
a backend that cannot run a triangle command in this build).

## Window

Run from a Windows desktop session:

```powershell
$sandbox = './build/windows-vs2026-x64/Develop/origo-sandbox.exe'
& $sandbox
```

Resize, minimize and restore the window, then close it with Escape or the close
button. The sandbox renders continuously with two frame slots, and FIFO paces
it to the display. No frames are acquired while the window is minimized. A
resize or restore rebuilds the swapchain on the same device and surface. The
log reports each swapchain generation, the image index and graphics timeline
value of each presented frame, and how and when each generation was released.

### Automated window checks

From a Windows desktop session with the Vulkan SDK installed, run from the
repository root with Python 3.8 or newer:

```powershell
python apps/sandbox/tests/run_window_checks.py --output build/runs/window
python apps/sandbox/tests/run_window_checks.py --output build/runs/window-trace --api-dump
python apps/sandbox/tests/run_window_checks.py --backend d3d12 --output build/runs/window-d3d12 --desktop-pixels
```

The first command drives the resize, minimize, restore and close sequences under
synchronization validation. The second repeats them with the API dump layer and
compares the native Vulkan calls with the sandbox log. Each invocation tests
one adapter and writes a log per case and `manifest.json` in a new output
directory. See `--help` for `--sandbox`, `--adapter`, `--case` and `--timeout`.
The D3D12 command requires a build with `ORIGO_DEPLOY_D3D12_DEBUG_LAYER=ON`
and checks both native diagnostic queues. `--desktop-pixels` raises the
sandbox window without giving it keyboard focus and samples five visible
client points per observed generation.

Add `--draw-triangle` to exercise the triangle scene through the same window
lifecycle. The runner checks pipeline reuse across size changes and, with
`--desktop-pixels`, also samples near the resized client's bottom-right edge.
A Vulkan `--api-dump` run verifies pipeline creation, viewport, scissor and
draw arguments against the swapchain generation.

### Sandbox menu and graph inspector

On Windows, configure the Sandbox with `ORIGO_BUILD_RENDERGRAPH=ON`,
`ORIGO_BUILD_SHADER_SAMPLE=ON` and `ORIGO_BUILD_SANDBOX_OVERLAY=ON`. Run
`origo-sandbox --graph-overlay --backend vulkan` (or select `d3d12`).
**Inspector** displays the latest submitted output's case, independent and output submission points, passes and barrier reasons. Hiding the inspector keeps the menu open.
Select **Clear**, **Triangle** or **Graph diagnostics** in the same window. Clear holds red
for one second from its first presented red frame on each entry. Graph diagnostics offers
**Alternate** and an orientation check (**Quadrants**). Selections take effect on the next
submitted color frame. A missing triangle shader disables that choice and displays its reason.

With `BUILD_TESTING=ON`, CTest checks the inspector's displayed text in a standalone ImGui
context, exercises acquire/present outcomes with the scripted RHI, and runs the RGBA8 pixel
comparison on each configured backend.

```powershell
ctest --test-dir build/windows-vs2026-x64 -C Develop -R '^origo-sandbox-' --output-on-failure
```

For strict native diagnostics, use the offscreen test executable and the
interactive Sandbox. Run the window checks from a Windows desktop session.

```powershell
$overlayTest = './build/windows-vs2026-x64/Develop/origo-sandbox-overlay-tests.exe'
$sandbox = './build/windows-vs2026-x64/Develop/origo-sandbox.exe'
python apps/sandbox/tests/run_graph_overlay.py --overlay-test $overlayTest --backend vulkan --strict-validation
python apps/sandbox/tests/run_graph_overlay.py --overlay-test $overlayTest --backend d3d12 --strict-validation
python apps/sandbox/tests/run_graph_overlay.py --sandbox $sandbox --backend vulkan --window --strict-validation
python apps/sandbox/tests/run_graph_overlay.py --sandbox $sandbox --backend d3d12 --window --strict-validation
```

Add `--desktop-pixels` to sample the presented case and inspector. The runner checks
orientation before and after resize, two red-to-cyan transitions, and triangle color across
inspector toggles, minimize and restore. The window, device and graphics timeline survive
the entire sequence.

Use `tests/run_menu_deployment.py --sandbox <exe> --backend <backend> --other-profile <artifact>
--output <directory>` from the Sandbox directory to test incomplete deployments. Supply a
DrawTriangle container built only for the opposite backend. The runner copies the runtime
into a temporary directory and checks both menu availability and explicit CLI errors.

### Profiling the menu cases

Enable both `ORIGO_BUILD_PROFILING` and `ORIGO_ENABLE_PROFILING` with the overlay.
The Sandbox has its own session and does not require the Viewer or Render module.
Open **Profiler** to show the compact panel. **Record** starts on the next operation.
Click a history row to hold it and inspect its passes. The **Inspector** option
retains independent graphs while recording. Hiding the Profiler keeps recording.

Clear, Triangle and Graph diagnostics each submit an independent background graph.
An acquired image adds a second graph for composition and UI. Skipped acquisition
leaves only the first submission. The history associates late timestamps with the
original operation, including across case changes and presentation retries.

Use **Measure** to collect up to 300 members by operation, independent graph or output.
Switching cases seals a partial report. Clear's automatic red-to-cyan transition
stays in the same case. Select a percentile to inspect the frozen member and use
**Export JSON** to write a new `origo.measurement/3` file. In Sandbox reports
`sceneGraph` and `sceneNs` describe the independent graph. There is no scene
sequence or geometry work sample. Each timed graph records its clock stage and
keeps admission (`issue`) separate from read or decode errors (`failure`).
Use `python -B apps/viewer/tests/run_measurement.py --report <file.json>` to
check the frozen members and ranks offline. The reader also accepts v2 reports.
A valid partial report returns a nonzero exit status.

Run the automated desktop check with a new output directory per run. Repeat with
`--backend d3d12` and use `--adapter` to select a specific device.

```powershell
python apps/sandbox/tests/run_profile_window.py --sandbox $sandbox --backend vulkan --output build/sandbox-profile/vulkan
```

## Offscreen red/cyan recipe

From the repository root:

```powershell
python apps/sandbox/tools/run_clear_recipe.py --strict-validation --output build/runs/red-cyan
python apps/sandbox/tools/run_clear_recipe.py --strict-validation --verify build/runs/red-cyan
python apps/sandbox/tools/run_clear_recipe.py --strict-validation --row-alignment 256 --output build/runs/red-cyan-padded
python apps/sandbox/tools/run_clear_recipe.py --backend d3d12 --strict-validation --output build/runs/red-cyan-d3d12
```

The runner reads [recipes/red-cyan.json](recipes/red-cyan.json), starts the
sandbox once with both colors, writes `red.npy`, `cyan.npy` (`uint8[5,7,4]`,
RGBA) and `manifest.json`, and compares all 35 pixels of each frame.
`--verify` rechecks a saved result from its files without a GPU. See `--help`
for `--sandbox`, `--adapter` and `--recipe`. Give each capture its own
directory. Both commands exit nonzero on failure.

`--strict-validation` checks synchronization validation for Vulkan and the
D3D12 and DXGI InfoQueues for D3D12. Configure with
`-DORIGO_DEPLOY_D3D12_DEBUG_LAYER=ON` and build the sandbox to deploy the
matching Agility SDK Debug Layer. The D3D12 capture uses a 256-byte row pitch
and a 512-byte offset by default. The manifest identifies the backend,
adapter and runtime, and links to the native diagnostic log for offline
verification. Without `--strict-validation`, the capture records
`validation.status: not-checked`.

To confirm that verification catches stale data, copy a result directory,
replace its `cyan.npy` with its `red.npy` and run `--verify` on the copy. It
must fail at cyan pixel (0, 0).

For the shader sample, pass `--recipe apps/sandbox/recipes/draw-triangle.json`
to the capture and verify commands. The recipe checks all 35 RGBA8 pixels
against `(0,128,255,255)` with one quantization level of tolerance in green.

## Tests

With `BUILD_TESTING=ON`, CTest registers one triangle test per enabled backend with
a matching shader profile. `origo-sandbox-triangle-graph-<backend>` runs the manual
path and compares it with RenderGraph. Without RenderGraph,
`origo-sandbox-triangle-<backend>` runs the manual path alone.
The extended `origo-sandbox-gpu-timing-<backend>` checks run the same triangle graph
with timing off, graph only, graph plus draw, and graph plus both pass bodies.
They compare pixels, graph dumps and submission points, then recompute durations
from the raw timestamps. Use `--capture-triangle --execution graph --gpu-timing all`
to inspect the `gpuTiming` record alongside the normal frame.

From the repository root after building the VS 2026 preset:

```powershell
ctest --test-dir build/windows-vs2026-x64 -C Develop -L sandbox --output-on-failure
```

The smoke tests use the deployed executable and shader, launch by name from a
separate working directory, and check the offscreen recipe's pixels. They do
not require a desktop or validation layers and skip if adapter selection finds
no eligible adapter.

The log checks and failure handling of both runners run without a GPU:

```powershell
python -m unittest discover -s apps/sandbox/tests
```

See the [RHI tests](../../src/rhi/tests/README.md) for the swapchain
cancellation, rebuild, fault contract and readback checks.
