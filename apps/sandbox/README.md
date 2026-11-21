# Origo sandbox

`origo-sandbox` clears a Vulkan target in a window or offscreen and is the entry
point for the window and readback checks. Build it as described in the
[repository README](../../README.md). The run results are recorded in the
branch notes of the [Origo design documents](https://github.com/airiness/gglab-origo-docs).

In Visual Studio, **origo-sandbox** is the default startup project with
`--list-adapters` as its debugger argument. Change the argument to `--window`
in the project's debugging properties to see the window on F5. Press Ctrl+F5 to
keep the console open without the debugger.

## Command line

| Arguments | Effect |
|---|---|
| `--list-adapters` | List the Vulkan loader version and each GPU's name, UUID, LUID when the driver reports one, API version and driver, then the Vulkan details: raw driver version, driver ID, conformance version and graphics queue family. |
| none | Select an adapter, create the offscreen device and queue, and exit. |
| `--capture-clears R G B A R G B A` | Clear the 7×5 RGBA8 target to two colors in turn and print both readbacks for the recipe runner. Channels are in [0, 1]. |
| `--window` | Render red for about one second, then cyan until the window is closed. |
| `--window --background` | Run the same window without activating it. |
| `--window --test-cancel <acquire\|record> <continue\|rebuild\|close>` | Return an acquired image after acquire or after recording, then continue, rebuild the swapchain or close. |
| `--window --test-fault <case>` | Inject one fault. An invalid argument prints the usage line with every case name. |
| `--window --test-rebuild-chain <fifo\|mailbox>` | Present once on each of two generations and rebuild after each, then run the window. |

Add `--adapter <uuid>` to any mode except `--list-adapters` to use that GPU.
Without it, the sandbox tries discrete GPUs, then integrated GPUs, then other
devices, and sorts each group by UUID.

The exit code is 0 on success, 1 on a Vulkan error, a failed check, a terminal
injected fault or an unknown or ineligible adapter, and 2 on invalid arguments,
including a malformed UUID.

## Window

Run from a Windows desktop session:

```powershell
$sandbox = './build/windows-vs2026-x64/Develop/origo-sandbox.exe'
& $sandbox --window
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
```

The first command drives two Win32 lifecycle sequences, six cancellations, ten
injected faults and the FIFO and MAILBOX rebuild chains under synchronization
validation. The second repeats them with the API dump layer, compares the
native Vulkan calls with the sandbox log and checks that at most three command
pools exist. A rebuild chain passes only if both replaced generations are
released while the window still presents. Without present fences, MAILBOX must
be rejected when the swapchain is created. Each invocation tests one adapter
and needs a new output directory. See
`--help` for `--sandbox`, `--adapter`, `--case` and `--timeout`. A required
layer that does not load fails the run. The output holds a log per case and a
`manifest.json`. These checks do not look at desktop pixels; use plain
`--window` for that.

To run one case by hand with synchronization validation:

```powershell
$env:VK_LOADER_LAYERS_ENABLE = 'VK_LAYER_KHRONOS_validation'
$env:VK_KHRONOS_VALIDATION_VALIDATE_SYNC = 'true'
& $sandbox --window --test-cancel record rebuild
& $sandbox --window --test-fault wait-timeout
```

Fault cases require a Debug or Develop build. A fault case prints a `[simulation]`
line naming the Vulkan call it skipped, which call of that kind it was and the
`VkResult` it substituted.

## Offscreen red/cyan recipe

From the repository root:

```powershell
python apps/sandbox/tools/run_clear_recipe.py --strict-validation --output build/runs/red-cyan
python apps/sandbox/tools/run_clear_recipe.py --strict-validation --verify build/runs/red-cyan
python apps/sandbox/tools/run_clear_recipe.py --strict-validation --row-alignment 256 --output build/runs/red-cyan-padded
```

The runner reads [recipes/red-cyan.json](recipes/red-cyan.json), starts the
sandbox once with both colors, writes `red.npy`, `cyan.npy` (`uint8[5,7,4]`,
RGBA) and `manifest.json`, and compares all 35 pixels of each frame.
`--verify` rechecks a saved result from its files without a GPU. See `--help`
for `--sandbox`, `--adapter` and `--recipe`. Give each capture its own
directory. Both commands exit nonzero on failure.

`--strict-validation` also requires evidence that synchronization validation
ran and reported nothing, so matching pixels alone do not pass. Without it the
capture is a pixel-only check recorded as `validation.status: not-checked`.
Passing the flag to `--verify` rejects pixel-only captures.

To confirm that verification catches stale data, copy a result directory,
replace its `cyan.npy` with its `red.npy` and run `--verify` on the copy. It
must fail at cyan pixel (0, 0).

## Tests

The log checks and failure handling of both runners run without a GPU:

```powershell
python -m unittest discover -s apps/sandbox/tests
```

The RHI readback contract test runs on each eligible Vulkan adapter. From a
top-level build with `BUILD_TESTING=ON`:

```powershell
ctest --test-dir build/windows-vs2026-x64 -C Develop -R origo-rhi-readback --output-on-failure
```
