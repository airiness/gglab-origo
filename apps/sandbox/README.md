# Origo sandbox

Install Visual Studio with the x64 C++ tools and C++ CMake tools, and a Vulkan
1.4 SDK. Double-click [open-vs.bat](../../open-vs.bat) in the repository root
to generate `build/windows-vs2026-x64/Origo.slnx` and open it in VS 2026.
For VS 2022, run `.\open-vs.bat windows-x64` to generate and open
`build/windows-x64/Origo.sln`. Each solution contains all three configurations.

The standalone sandbox fetches the SHA-256-pinned nlohmann/json v3.12.0
release at first configure. For an offline build, pass
`-DFETCHCONTENT_SOURCE_DIR_NLOHMANN_JSON=<local-v3.12.0-source-directory>`
to CMake. A parent project can also provide the v3.12.0
`nlohmann_json::nlohmann_json` target.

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

The tested builds, adapters, results and limits are recorded in the branch notes of the [Origo design documents](https://github.com/airiness/gglab-origo-docs) (`worklog/0003-vulkan-sandbox.md`).

## Step 0 window smoke test

From a Windows desktop session, run the Develop build with `--window`:

```powershell
$sandbox = './build/windows-vs2026-x64/Develop/origo-sandbox.exe'
& $sandbox --window
```

Add `--adapter <uuid>` to select a specific GPU from `--list-adapters`.

The window shows red for about one second, then stays cyan until closed with
Escape or the close button. Resize it, then minimize and restore it. Once any
already-acquired image has been returned, no new frames are acquired or
submitted while minimized. On resize or restore, the sandbox rebuilds the
swapchain on the same device and surface and redraws the current color.
Interactive dragging is coalesced by the Win32 message loop; the new extent
is applied after the drag ends.

The log reports the selected GPU, the actual extent and FIFO mode of each
swapchain generation, and the image index and graphics timeline value of each
presented frame. The timeline does not restart when the swapchain changes.
Window mode does not change the default offscreen mode.

Old generations are kept until their graphics work and presentation use have
settled. The log identifies the retirement method: present fences when
`VK_KHR_swapchain_maintenance1` or `VK_EXT_swapchain_maintenance1` is available,
or a signaled reacquire fence for a previously presented image of the new
generation with base WSI. In the latter case the sandbox may redraw the same
color to obtain that proof. At final shutdown, base WSI still uses device idle
without a separate completion fence for the last present.

`--window --background` runs the normal window loop without activating the
window and starts it at the bottom of the Z order. `--test-cancel` and
`--test-fault` also start without activation. The logs do not verify desktop
pixels; use plain `--window` to check the on-screen colors.

### Run the automated window checks

From a Windows desktop session with the Vulkan SDK installed, build the
sandbox and run the checks from the repository root with Python 3.8 or newer:

```powershell
python apps/sandbox/tests/run_window_checks.py --output build/runs/window
python apps/sandbox/tests/run_window_checks.py --output build/runs/window-trace --api-dump
```

Each invocation uses one adapter and a new output directory. The default
executable is the VS 2026 Develop build. Use `--sandbox <exe>` for a different
build, `--adapter <uuid>` for a specific GPU, or repeat `--case <name>` to
select individual checks (see `--help`). The per-process deadline is 30 seconds
by default; override it with `--timeout <seconds>`.

The default run covers two Win32 lifecycle cases, six cancellation cases and
nine injected-fault cases with synchronization validation. `--api-dump`
repeats the selected cases in separate processes with only the API dump layer
of the two test layers. It checks the native acquire, submit, present and wait
calls against the sandbox records. The required layer must be observed in
each run; a missing layer is a failure, not a clean result.

`resize-minimize-restore` drives the normal loop from a separate process:
it resizes the client, minimizes before the scheduled cyan frame, holds the
window minimized across that deadline, restores at the previous client
extent, resizes twice more, and sends `WM_CLOSE`. `close-minimized` sends
`WM_CLOSE` without restoring. The runner verifies the observed client sizes,
frame timeline, generation replacement and retirement. The API dump pass
also checks that no acquire, submit or present call occurred while minimized,
that swapchain replacements reused the same device and surface, and that
old generations were destroyed before close.

The output contains a merged log for each case and mode and `manifest.json`
with the executable hash, build configuration, GPU UUID and driver, actual
retirement path and per-case results. Timed-out or failed cases keep their
logs and cause a nonzero runner exit. A terminal fault passes its check only
if the sandbox returns the expected error and records the correct stop.

The background window checks do not verify desktop pixels or offscreen
readback; verify those separately. The window and recipe runners' log and failure
checks can be tested without a GPU with `python -m unittest discover -s apps/sandbox/tests`.

### Cancel an acquired image

If the window closes or changes size between acquire and submit, the sandbox
returns the acquired image with a separate `cleanup` submit and present. It
never submits the discarded clear recording. A cleanup may briefly show black
and does not advance the red/cyan sequence.

To exercise the same cleanup deterministically in a Windows desktop session:

```powershell
& $sandbox --window --test-cancel acquire continue
& $sandbox --window --test-cancel record rebuild
& $sandbox --window --test-cancel record close
```

Both cancellation points (`acquire` or `record`) can be combined with all
three follow-ups. `continue` runs enough iterations to reuse frame slots;
`rebuild` recreates the swapchain after cleanup; `close` exits after cleanup.
The first two cases run the normal red/cyan sequence before exiting. In the
`record` case a caller-owned CPU test retirement item waits for the reserved
value. The test rejects waiting on that value before submission and releases
the item only after the cleanup signals it. The log identifies the acquisition,
swapchain generation, image index and actual timeline value of each cleanup.
To enable Vulkan synchronization validation for these runs, set:

```powershell
$env:VK_LOADER_LAYERS_ENABLE = 'VK_LAYER_KHRONOS_validation'
$env:VK_KHRONOS_VALIDATION_VALIDATE_SYNC = 'true'
```

### Inject a window fault

Use one `--test-fault` case at a time, without `--test-cancel`:

```powershell
& $sandbox --window --test-fault submit-not-enqueued
& $sandbox --window --test-fault wait-timeout
& $sandbox --window --test-fault device-lost
```

The frame-fault tests confirm a real first frame, then inject the fault on
frame 2. The two `shutdown-*` cases instead run the normal window loop through
both presentations and inject only during explicit shutdown. A `[simulation]` line names the skipped Vulkan call, attempt and
substituted `VkResult`. The layer settings above still validate every real
call. Collect API dumps in a separate run from synchronization validation.
The simulation does not reset the GPU, exhaust driver memory, or delay an
actual Vulkan wait.

| Case | Expected result |
|---|---|
| `submit-not-enqueued` | Retry the same clear batch and reservation once, then present. Exit 0. |
| `cleanup-not-enqueued` | Retry the same cleanup batch once and return the original image. Exit 0. |
| `cleanup-exhausted` | Both cleanup attempts fail before enqueue. Do not present or wait for the reservation; report the unresolved image and exit 1. |
| `present-not-enqueued` | Retry only present; the clear is already submitted. Exit 0. |
| `wait-timeout` | Retry waiting for the same real timeline signal within the wait budget. Exit 0. |
| `wait-exhausted` | Both normal waits time out. Stop dispatch, report the last confirmed point and keep the in-flight objects for teardown. Exit 1. |
| `device-lost` | Treat the second submit as lost, not as retryable. Stop dispatch without submitting cleanup or waiting for the reservation. Exit 1. |
| `shutdown-wait-timeout` | Both frames presented; the final graphics wait times out. Report `vkWaitSemaphores`, submitted 2, confirmed 0, and exit 1. |
| `shutdown-device-lost` | Both frames presented and graphics completed; only the final idle wait reports device loss. Report `vkDeviceWaitIdle`, submitted and confirmed 2, and exit 1. |

A normal window exit includes the result of `WindowDevice::Shutdown()`. Earlier
terminal frame faults print `Fault test stopped as expected` and return nonzero.
Destructor fallback uses real Vulkan calls, never a simulated result, to decide
whether objects can be destroyed. A successful fallback does not turn the
reported shutdown failure into success. If completion is unconfirmed and the
device is not known lost, objects are kept until process exit. The
ordinary base-WSI shutdown limitation above still applies. This fixture is
window-only and does not change offscreen capture behavior.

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
memory type.

An unknown or ineligible UUID exits with code 1. For a negative smoke test,
pass `--adapter 00000000-0000-0000-0000-000000000000` after confirming that
UUID is absent from the inventory. A malformed UUID exits with code 2.

## One-frame GPU readback

Run `origo-sandbox --clear-red` to clear a 7×5 RGBA8 attachment to opaque red
and copy it to a host-visible buffer in one graphics submission. Add
`--adapter <uuid>` to select a specific GPU. The sandbox waits for the signaled
timeline value and checks all four mapped bytes of every pixel. A passing run
prints `35/35 pixels match` and the completed timeline value. A Vulkan error
or pixel mismatch returns exit code 1. A mismatch also reports the first
failing coordinate and the actual RGBA bytes.

## Adapter inventory

`--list-adapters` uses the installed Vulkan loader and drivers. It reports the
loader version and each physical device's name, UUID, API version, raw driver
version and first graphics-capable queue family. An empty inventory has count
zero. The command exits with 0 on successful enumeration, 1 on a Vulkan
initialization or enumeration error, and 2 on invalid arguments.

## Two-frame offscreen acceptance

From the repository root, build the Develop sandbox, then run the checked-in
[red/cyan recipe](recipes/step0-red-cyan.json) with Python 3.8 or newer.

```powershell
python apps/sandbox/tools/run_clear_recipe.py --strict-validation --output build/runs/red-cyan
python apps/sandbox/tools/run_clear_recipe.py --strict-validation --verify build/runs/red-cyan
```

The runner defaults to the VS 2026 Develop executable. Use `--sandbox <exe>`
for another build, `--adapter <uuid>` for a specific GPU, and `--recipe <path>`
to select the input file. Give each capture its own result directory. Offline
verification opens the published arrays and uses the same recipe. Both
commands exit nonzero on failure.

The runner starts one sandbox process with both clear colors. The host reuses
the same device and color attachment, records one graphics submission per
step, waits for its timeline point, and copies the mapped bytes before the
next clear. The expected colors stay in the runner. It writes `red.npy` and
`cyan.npy` as `uint8[5,7,4]` in RGBA order and compares all 35 pixels in each
file. The same exporter also checks a 2×2 CPU fixture with a four-byte offset
and a twelve-byte row pitch.

`manifest.json` records the recipe and executable hashes, build configuration,
GPU UUID and driver details, readback layout, timeline points, and comparison
results. `--strict-validation` selects the same synchronization-validation
settings as the window suite. Even if both arrays match, missing validation
layer or synchronization-enable evidence, a VUID, sync hazard, or validation
warning/error fails publication. Inspect `validation`, per-frame `comparison`,
and `loader.log` separately. Offline verification of a strict capture rechecks
its saved log; passing the flag to `--verify` also rejects pixel-only captures.

Omit the flag on capture for the original pixel-only smoke test. It inherits
the configured layer filters and does not require the SDK validation layer;
`validation.status: not-checked` is not a clean validation result. Both modes
record the layers the loader reported inserting (null means unreported).

To test stale data, copy a completed result directory, replace its `cyan.npy`
with its `red.npy`, and run `--verify` on the copy. The expected outcome is
exit code 1 at cyan pixel (0, 0), with actual RGBA [255, 0, 0, 255].
