# Origo Hub

Open the full Windows solution with `open-vs.bat all`, select **origo-hub** as the startup
project and press F5. The Hub creates its own window, graphics device and ImGui session.
Click **Courtyard** or **Clear**, or use Tab and Enter to select a window. The current build
previews the selection only. Run the standalone Viewer or Sandbox to open the selected scene.

The Windows development presets enable `ORIGO_BUILD_HUB`. Other builds can opt in with
`-DORIGO_BUILD_HUB=ON` when both Viewer and Sandbox are enabled. The Sandbox graph overlay
is optional. Building `origo-hub` deploys the ImGui shader next to the executable under
`shaders/DevtoolsOverlay/`.

The following options apply to the Hub's own device and window.

| Option | Behavior |
|---|---|
| `--backend vulkan` or `--backend d3d12` | Default to Vulkan if compiled in, otherwise D3D12. |
| `--adapter <uuid>` or `--adapter luid:<16 hex digits>` | Require a matching adapter. Use `origo-viewer --list-adapters` with the same backend to inspect identifiers. |
| `--window-diagnostics` | Show without activation and log frame submissions, selections and window lifecycle events. |

The `origo-hub-frame` CTest uses the scripted RHI backend to check font upload, color versions,
presentation and cancellation. It requires the SPIR-V shader profile. For a desktop check, try
both backends, select each option, resize, minimize, restore and close while minimized.
