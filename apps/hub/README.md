# Origo Hub

Open the full Windows solution with `open-vs.bat all` and press F5 with no arguments.
The default startup project is **origo-hub**. Choose it once if Visual Studio remembers
a different project. You can also run `origo-hub.exe` directly.

Choose a mode on the left, edit the target settings and press **Run**. Double-click
a mode or a favorite to launch it immediately. Close the application window to return
to the Hub. Press Enter to repeat the last launch, including after a fresh F5.
Close the Hub to end the session.

Each Hub window starts with a fresh 60 Hz frame limit. Input wakes the window immediately.
While minimized, Hub finishes pending output and then waits for input. Restoring the window
rebuilds the swapchain and allows a frame as soon as the previous output is ready. Run ends
the current UI frame without acquiring another image.

Viewer launches can request Geometry Work statistics or Detailed per-item checks. Choose
automatic capacity or an explicit limit (including zero). The setting is saved with the launch;
the Viewer owns collection and closes its session before returning to the Hub.

| Mode | Options |
|---|---|
| Viewer / Courtyard | Start playing or pause at a nonnegative time in seconds. |
| Viewer / Fixed shot | Overview, Reverse or Reverse Edited, without the editing panel. |
| Viewer / Raster Fixture | Open the two-instance test scene. |
| Console / GPU adapters | List once, enter an interactive prompt or watch for changes every two seconds. |

### Returning from a console task

The console belongs to the whole debug session. Keep it open. **List once** prints
the adapters and returns immediately. For **Interactive**, focus the console and
type `list`, `watch` or `help`. Type `back` or `exit` and press Enter to return to
the Hub. In **Watch** or **Interactive**, Ctrl+C in the console cancels just this
task. The Hub reports **Cancelled** after cleanup. Closing the console itself can
end the whole process, as can Stop Debugging in Visual Studio.

The **Filter** setting selects all adapters or a single UUID or LUID on the chosen
backend. Each query uses a temporary RHI instance. It does not test presentation.
For a standalone run, use `origo-hub.exe --backend vulkan --console watch`.
This path skips the Hub window and settings. End of input completes the task.
Cancellation returns exit code 130. The prompt accepts only the commands above.
Each line accepts up to 80 printable ASCII characters. Backspace edits the line.
An unsupported character or overflow rejects the entire line at Enter. Ctrl+C
and end of input still work while the rest of that line is being discarded.

### Launch settings

**App backend** and **Adapter** configure the target. Open the adapter list or use
**Refresh** to query the selected backend. Auto leaves selection to the application.
An explicit GPU uses a unique UUID or LUID. Windows can change LUIDs after a reboot.
Choose Auto or a current device if a saved identity is missing or ambiguous. The
application checks presentation support against its own surface at startup.

**Copy Command** places the standalone PowerShell invocation on the clipboard.
**Add favorite** saves the current setup. Select a favorite to edit or remove it.
The Hub writes favorites and the last launch to `origo-hub.json` beside the current
executable. It saves the launch before calling the target, so stopping at a breakpoint
still leaves the setup available. Startup never launches the saved application automatically.
An unreadable or incompatible settings file is preserved. Move it aside to start fresh.
Window placement lasts only for the current session.

A version 1 file containing a retired `clear`, `triangle` or `menu` launch is
read-only for the session. A retired selection cannot run or copy a replacement
command. Explicitly select a Viewer or Console task to continue. Other favorites
and adapter choices remain available. To resume saving, back up the file and
remove the retired entries or move the file aside before restarting Hub.
See [Running Origo checks](../../TESTING.md) for standalone graphics checks.

Breakpoints in Hub and Viewer work in one process on one thread. Each window owns
its graphics device and finishes teardown before the next window starts. The log numbers
each run. A target startup failure returns to the Hub after successful cleanup. A failed
shutdown, a thread quit or a failure in the Hub itself ends the session.

The Windows development presets enable `ORIGO_BUILD_HUB`. Other builds can opt in with
`-DORIGO_BUILD_HUB=ON` on Windows with the windowed Viewer enabled.
Building `origo-hub` also builds the standalone Viewer for copied commands and
deploys the shared shaders and runtime. Run calls the linked entry point directly.

The header reports the Hub's own backend and GPU. Command-line backend and adapter
overrides apply to the Hub window or to the standalone console task. The footer
reports the target's result. Separate notices keep that result visible when settings
cannot be saved or the adapter preview fails. Hover a notice for details.

| Option | Behavior |
|---|---|
| `--backend vulkan` or `--backend d3d12` | Default to Vulkan if compiled in, otherwise D3D12. |
| `--adapter <uuid>` or `--adapter luid:<16 hex digits>` | Require a matching adapter. Use `origo-viewer --list-adapters` with the same backend to inspect identifiers. |
| `--window-diagnostics` | Show Hub and Viewer without activation. Log Hub control rectangles, monotonic frame starts in nanoseconds and Viewer window diagnostics. |
| `--console list`, `--console interactive` or `--console watch` | Run a GPU adapter task directly. Cannot be combined with `--window-diagnostics`. |

### Verification

Run `open-vs.bat all` and `open-vs.bat viewer` with the same VS preset.
From the repository root, run the matching command below to check both solutions'
startup projects, header verification folders, Hub dependencies and the Viewer
filter. Visual Studio can remember a different startup project for each workspace.

```powershell
python -B tools/check_vs_workspaces.py build/windows-vs2026-x64/Origo.slnx
python -B tools/check_vs_workspaces.py build/windows-x64/Origo.sln
```

The `origo-hub-frame` CTest requires the SPIR-V shader profile and covers keyboard focus,
copying, concurrent notices, font upload, color versions, presentation, cancellation
and repeated suboptimal acquire and present results. The
`origo-hub-dispatch` CTest checks arguments, settings, adapter identities, recovery,
cleanup failure and thread quit without a GPU. The `origo-hub-console` CTest checks
redirected input, cancellation, exit codes and invalid arguments without shaders.

On a Windows desktop, run the following from the repository root. Hub returns
between four Viewer launches: interactive courtyard, Raster Fixture, fixed shot,
then courtyard again. Additional runs check saved settings, favorites, detailed
work, missing shaders with unreadable preferences and thread quit. The driver
checks the Hub frame limit during pointer motion and across reentry, exercises minimize and
restore, then clicks named controls using the latest frame for the current client extent.
For D3D12 the handoff check verifies the SDK version requested and loaded by each Hub
instance and checks that the runtime came from the temporary deployment.
With both backends enabled, add `--cross-backend` to the handoff or profiler
check to switch backends for the fixed camera.
Use separate output directories for each backend. Add `--strict-validation` to require
Vulkan synchronization validation and the D3D12 Debug Layer for the respective runs.

```powershell
python -B apps/hub/tests/run_handoff.py --hub build/windows-vs2026-x64/Debug/origo-hub.exe --backend vulkan --output build/hub-check-vulkan
python -B apps/hub/tests/run_console.py --hub build/windows-vs2026-x64/Debug/origo-hub.exe --backend vulkan --output build/hub-check-vulkan
```

The console check uses a private Windows console for key input and Ctrl+C events.
It verifies input mode restoration, five returns on one thread and a thread quit
while waiting at the prompt.

With profiling enabled, use a fresh output directory for the profiler handoff
check. It requires strict validation. Leave the windows untouched while it selects
a Scene GPU peak, inspects a retained graph, compares measurement exports and
exercises input routing. It closes the first Viewer during collection, checks
that each new Viewer starts clean and verifies a fresh export and ranked
selections against the final run.
See `receipt.json` and `native.log`.

```powershell
python -B apps/hub/tests/run_profile_handoff.py --hub build/windows-vs2026-x64/Develop/origo-hub.exe `
    --backend vulkan --output build/hub-profile-vulkan
```
