# Hub tests

Run the PowerShell examples from the repository root. See [Hub](../README.md) for normal
use and [Running Origo checks](../../../TESTING.md) for build setup and acceptance.

## Checking Mesh reentry

Run `origo-hub-dispatch` and `origo-hub-frame` first. Both are CPU tests. The
second uses scripted input to check Copy, unavailable settings and recovery.

For a device run use a fresh deployment copy, a qualified adapter and validation.
Start Hub with `--window-diagnostics --backend <backend> --adapter <id>`, saving
combined stdout and stderr from launch through shutdown. Select the same
backend and explicit adapter for Viewer. Use Overview with geometry work off.
Close each Viewer after presentation and return to Hub between launches.

1. Launch default Direct, then check **Mesh (unlit)** and launch again.
2. While back in Hub, temporarily move only the copy of
   `shaders/SceneShaders/ResolveVisibility.orsc` outside the deployment.
   Retry Mesh and check the failure. Restore the file even if the check fails.
3. Retry unchanged, then clear **Mesh (unlit)**, launch Direct and exit Hub.

From the checkout, check the saved log offline with the original selector.

~~~powershell
python -B -E -S apps/hub/tests/check_mesh_handoff.py $log --backend $backend --adapter $id --strict-validation
~~~

The reader matches each request to its own launch, Viewer device, scene and
output records, swapchain releases and exit result. Only the missing-program
visit may fail. Sequence numbers and submission points can restart on reentry.
Keep device qualification, process exit, exact deployed files and window
ownership checks alongside the log. A standalone Viewer log cannot establish
Hub handoff. See also the [Viewer checks](../../viewer/tests/README.md#fixed-view-consumption).

### Interactive courtyard reentry

Use a fresh Hub deployment with window diagnostics, validation and an explicit
adapter. Choose **Courtyard** paused at zero. Follow the
[interactive Viewer sequence](../../viewer/tests/README.md#interactive-courtyard-consumption)
on each visit, closing the Viewer to return to Hub. Start with default Direct
and no work request. Then enable Mesh and Statistics with automatic capacity.
Finally clear Mesh, select no work and repeat Direct. Exit Hub.

~~~powershell
python -B -E -S apps/hub/tests/check_mesh_handoff.py $log --backend $backend --adapter $id --interactive
~~~

This check requires validation on each segment. It verifies the three actual
launch commands, distinct scene owners, the Statistics switch inside the Mesh
visit, GPU probes and each return. Preserve the settings and native log from
this process separately from independently launched Viewer runs.

## Visual Studio workspaces

Generate all three workspaces with the same preset. Run `.\open-vs.bat all`,
`.\open-vs.bat viewer` and `.\open-vs.bat foundry`. Auto prefers VS 2026. Append
`--preset windows-x64` to each command to select VS 2022. Run the matching check.

```powershell
# VS 2026
python -B tools/check_vs_workspaces.py build/windows-vs2026-x64/Origo.slnx
# VS 2022
python -B tools/check_vs_workspaces.py build/windows-x64/Origo.sln
```

| Workspace | Directory under `build/` | Open | Default startup |
|---|---|---|---|
| All | `<preset>` | `Origo.sln` or `Origo.slnx` | `origo-hub` |
| Viewer | `<preset>-viewer` | `Origo.Viewer.slnf` | `origo-viewer` |
| Geometry Foundry | `<preset>-foundry` | `Origo.Foundry.slnf` | `origo-foundry` |

The checker covers the standard preset layouts. In-process Capture is off in All
and Viewer and on in the dedicated Foundry workspace. Offline Capture I/O stays
enabled in all three. The launcher preserves an existing All or Viewer
`ORIGO_BUILD_CAPTURE` setting. If the checker reports a custom cache, keep that
tree and its settings. For a standard check, use fresh sibling directories in
your [isolated verification area](../../../AGENTS.md#build-and-verification-storage).
For example, set `$root` to that area and run the following with VS 2026 CMake.
For VS 2022 use `windows-x64` and `Origo.sln` instead.

```powershell
$preset = 'windows-vs2026-x64'
$solution = 'Origo.slnx'
$all = Join-Path $root $preset
cmake --preset $preset -B $all -DORIGO_BUILD_CAPTURE=OFF
cmake --preset $preset -B "$all-viewer" -DORIGO_BUILD_CAPTURE=OFF -DORIGO_BUILD_HUB=OFF `
    -DORIGO_BUILD_FOUNDRY=OFF -DORIGO_BUILD_FOUNDRY_WINDOW=OFF -DORIGO_APP_COMPONENTS=
cmake --preset $preset -B "$all-foundry" -DORIGO_BUILD_HUB=OFF -DORIGO_BUILD_VIEWER=OFF `
    '-DORIGO_APP_COMPONENTS=app_entry;graph_capture' -DORIGO_BUILD_CAPTURE=ON
python -B tools/generate_vs_filter.py "$all-viewer/$solution" viewer
python -B tools/generate_vs_filter.py "$all-foundry/$solution" foundry
python -B tools/check_vs_workspaces.py "$all/$solution"
```

Check each startup target in a fresh workspace. Visual Studio can remember a local
override. Building Hub alone should deploy both standalone commands. Each standalone
window builds without the other app, tests or [offline Capture tools](../../../src/devtools/capture/README.md).
Check the **Tools**, **Tests/RenderGraph** and header verification folders in the
unfiltered solution. The filters include the corresponding app tests and dependencies.
The [Foundry filter](../../geometry-foundry/README.md#visual-studio) also includes
the separate replay and offscreen programs. The RenderScene geometry integration
test remains registered with Viewer disabled and stays outside the Foundry filter.
Check each program's dependencies separately even when the combined filter is
unchanged. Replay stays CPU-only. Offscreen excludes UI, other apps and tests.
Only the dedicated offscreen configuration builds `origo-foundry-offscreen-work`,
which must depend on `origo_render-bytecode`.

If the check reports a retired RHI or RenderGraph filter, verify its origin and
back it up outside the build tree before moving it. The launcher leaves retired
and custom filters alone. Regenerate through the launcher to refresh old startup
targets. Keep the selected preset, source directory and generator instance together.

Run `python -B -m unittest tools.tests.test_generate_vs_filter` for launcher, preset
and solution fixtures covering both file formats.

## CTest

After the [test build](../../../TESTING.md), run `ctest @tests -L '^hub$'`.

| Test | Coverage |
|---|---|
| `origo-hub-dispatch` | Arguments, settings, adapter identity, recovery, cleanup failure and thread quit without a GPU. |
| `origo-hub-frame` | Focus, copying, notices, font upload, color versions, presentation, cancellation and repeated suboptimal results. Requires SPIR-V. |
| `origo-hub-console` | Redirected input, cancellation, exit codes and invalid arguments without shaders. |

## Desktop checks

Use a Windows desktop and a fresh output directory for each run. Set `$build` to the
full solution directory. Repeat with `d3d12` for the other backend.

```powershell
$build = "build/windows-vs2026-x64"
$backend = "vulkan"
$hub = "$build/Develop/origo-hub.exe"
$out = "$build/hub-$backend-$(Get-Date -Format yyyyMMdd-HHmmss-fff)"
python -B apps/hub/tests/run_handoff.py --hub $hub --backend $backend --output "$out/handoff"
if ($LASTEXITCODE) { throw "Viewer handoff failed" }
python -B apps/hub/tests/run_console.py --hub $hub --backend $backend --output "$out/console"
```

- **Viewer handoff** runs Courtyard, Raster Fixture, a fixed shot and Courtyard again.
  It checks frame pacing during input and re-entry, minimize and restore, saved settings,
  favorites, Detailed work, missing shaders, unreadable preferences and thread quit.
  On D3D12 it verifies the requested and loaded SDK versions and the temporary deployment path.
  Add `--strict-validation` to `run_handoff.py` to require Vulkan synchronization validation
  or the deployed D3D12 Debug Layer.
- **Console** uses a private console to check key input, Ctrl+C, input mode restoration,
  five returns on the same thread and a thread quit while waiting at the prompt.

With both backends enabled, add `--cross-backend` to the Viewer or Profiler handoff
command to switch backends for the fixed shot.

## Profiler handoff

Use the [desktop setup](#desktop-checks) above with profiling enabled. This runner always
requires strict validation. Leave the windows untouched and use a new output directory.

```powershell
python -B apps/hub/tests/run_profile_handoff.py --hub $hub --backend $backend --output "$out/profile"
```

The runner selects a Scene GPU peak, inspects a retained graph and checks input routing.
It closes the first Viewer during collection, checks that each new Viewer starts clean
and compares ranked selections with the final export. Keep `receipt.json`, `native.log`
and the exported measurement reports together.
