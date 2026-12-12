# Origo Hub

Open the full Windows solution with `open-vs.bat all` and press F5 with no arguments.
The default startup project is **origo-hub**. Choose it once if Visual Studio remembers
a different project. You can also run `origo-hub.exe` directly.

Click **Courtyard** for the interactive Viewer or **Clear** for the Sandbox clear window.
Tab and Enter work from the keyboard. Close the application window to return to the Hub
and press Enter to launch the same choice again. Close the Hub to end the session.
The Hub remembers its window placement and selection for the lifetime of the process.

Breakpoints in all three applications work in one process on one thread. Each window owns
its graphics device and finishes teardown before the next window starts. The log numbers
each run. A target startup failure returns to the Hub after successful cleanup. A failed
shutdown, a thread quit or a failure in the Hub itself ends the session.

The Windows development presets enable `ORIGO_BUILD_HUB`. Other builds can opt in with
`-DORIGO_BUILD_HUB=ON` when both Viewer and Sandbox are enabled. The Sandbox graph overlay
is optional. Building `origo-hub` also builds the standalone executables and deploys
their shaders and runtime dependencies. The Hub calls the linked application entry points.

Backend and adapter overrides apply only to the Hub. Viewer and Sandbox choose their
own default backend and adapter and report the result when they return.

| Option | Behavior |
|---|---|
| `--backend vulkan` or `--backend d3d12` | Default to Vulkan if compiled in, otherwise D3D12. |
| `--adapter <uuid>` or `--adapter luid:<16 hex digits>` | Require a matching adapter. Use `origo-viewer --list-adapters` with the same backend to inspect identifiers. |
| `--window-diagnostics` | Show all three windows without activation. Enable Hub frame logs and Viewer window diagnostics. |

The `origo-hub-frame` CTest requires the SPIR-V shader profile and covers keyboard focus,
font upload, color versions, presentation and cancellation. The `origo-hub-dispatch` CTest
checks recovery, cleanup failure and thread quit without a GPU.

On an interactive Windows desktop, run the following from the repository root. The check
uses temporary deployments to exercise repeated launches, missing shaders and thread quit.
Use separate output directories for each backend. Add `--strict-validation` to require
Vulkan synchronization validation and the D3D12 Debug Layer for the respective runs.

```powershell
python -B apps/hub/tests/run_handoff.py --hub build/windows-vs2026-x64/Debug/origo-hub.exe --backend vulkan --output build/hub-check-vulkan
```
