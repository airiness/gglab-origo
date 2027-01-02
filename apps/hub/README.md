# Origo Hub

Hub lets you switch between [Viewer](../viewer/README.md) scenes and GPU adapter queries
in one Visual Studio debug session. Breakpoints in Hub and Viewer work on the same thread.

## Launch and return

1. From the repository root, run `.\open-vs.bat all` and press **F5** in Visual Studio.
   If Visual Studio remembers another startup project, select **origo-hub** first.
2. Double-click **Courtyard** to explore the scene, or select a mode, adjust its settings
   and click **Run**.
3. Close the application window to return to Hub. Choose another mode or close Hub to end
   the session.

| Mode | What it opens |
|---|---|
| Courtyard | The interactive scene, playing or paused at a chosen time in seconds. |
| Fixed shot | Overview, Reverse or Reverse Edited without the editing panel. |
| Raster Fixture | Two instances with editable transforms and section colors. |
| Geometry Storm (optional) | [Geometry Foundry](../geometry-foundry/README.md#geometry-storm) opens its own interactive window. |
| GPU adapters | A console that lists devices once, accepts commands or refreshes every two seconds. |

Hub limits its own window to 60 Hz and pauses drawing while minimized. Each window owns
its graphics device. After the target closes or fails to start, Hub shows the result in
the footer once cleanup succeeds. A failed shutdown or a thread quit ends the session.

## Launch settings

- **App backend** and **Adapter** configure the target. The header shows Hub's own
  backend and GPU. **Auto** lets the target choose. If a saved LUID changes after a
  reboot, click **Refresh** and select the GPU again.
- **Mesh (unlit)** explicitly selects the [Viewer Mesh path](../viewer/README.md)
  for the courtyard or a fixed shot. Leave it unchecked for the default lit Direct
  path. A failed Mesh launch returns to Hub with its selection intact. Restore the
  missing program or choose a supported adapter before retrying.
- **Geometry work** enables [Statistics or Detailed checks](../viewer/README.md#inspect-generated-geometry-work)
  for a Viewer launch. Choose automatic capacity or an explicit limit, including zero.
  Hub uses the full courtyard capacity for Mesh. Select Auto or 25 when observing it.
- **Copy Command** copies a standalone PowerShell command. **Add favorite** saves the
  current settings. Double-click a favorite to run it or select it to edit or remove it.

Hub saves favorites and the last launch in `origo-hub.json` beside the executable.
Press **Enter** to repeat that launch, even after a fresh **F5**. If Hub cannot read the file,
it preserves it. Move it aside to start fresh. Window placement lasts for one session.
Settings with a Mesh launch or favorite use version 2. Each courtyard entry then
names its `sceneProducer` explicitly. Older versions of Hub will ignore that file.
Direct-only setups continue to use version 1.

## Returning from a console task

**Keep the console open.** Closing it can end the whole debug session.
**List once** returns automatically. In **Interactive**, type `list`, `watch` or `help`.
In **Interactive** or **Watch**, enter `back` or `exit` to return to Hub, or press **Ctrl+C**
to cancel just the task. **Filter** narrows the list to one GPU. Adapter queries check
device availability. Viewer checks presentation support when it opens its window.

## Command line

Run `origo-hub.exe` directly after the [Windows build](../../README.md#quick-start).
Both Windows presets enable Hub, Viewer and Geometry Storm. For a custom Windows
build, enable `ORIGO_BUILD_HUB` and the windowed Viewer. Add `ORIGO_BUILD_FOUNDRY`
and `ORIGO_BUILD_FOUNDRY_WINDOW` for Geometry Storm. Hub builds each enabled
standalone executable for **Copy Command** and calls the corresponding window
entry in process for **Run**. Each visit starts with an empty world and a fresh
selection. Saved Foundry requests remain unavailable when this option is off.

| Option | Effect |
|---|---|
| `--backend vulkan` or `--backend d3d12` | Set the backend for Hub or its standalone console. The default is Vulkan when available, otherwise D3D12. |
| `--adapter <uuid>` or `--adapter luid:<16 hex digits>` | Require a matching GPU on that backend. |
| `--console list`, `--console interactive` or `--console watch` | Skip the Hub window and settings. Cancellation returns 130. |
| `--window-diagnostics` | Log controls, frame starts and Viewer diagnostics without activating the windows. Incompatible with `--console`. |

## Verification

See [Hub tests](tests/README.md) for [VS workspaces](tests/README.md#visual-studio-workspaces),
[Viewer and console checks](tests/README.md#desktop-checks) and
[Profiler handoff](tests/README.md#profiler-handoff).
