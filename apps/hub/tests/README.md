# Hub tests

Run the PowerShell examples from the repository root. See [Hub](../README.md) for normal
use and [Running Origo checks](../../../TESTING.md) for build setup and acceptance.

## Visual Studio workspaces

Generate **All** and **Viewer** with the same Visual Studio preset using
`.\open-vs.bat all` and `.\open-vs.bat viewer`. To select VS 2022 when both versions
are installed, append `--preset windows-x64` to both commands. Run the matching check.

```powershell
# VS 2026
python -B tools/check_vs_workspaces.py build/windows-vs2026-x64/Origo.slnx
# VS 2022
python -B tools/check_vs_workspaces.py build/windows-x64/Origo.sln
```

The check covers startup projects, header verification folders, Hub dependencies and
the Viewer filter. In the full solution the [offline Capture tools](../../../src/devtools/capture/README.md)
share **Tools** with `origo-shaderc`. The library and tests have their own folders.
Building Hub or the filtered Viewer must leave the offline tools out. Visual Studio
can remember a different startup project for each workspace.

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
