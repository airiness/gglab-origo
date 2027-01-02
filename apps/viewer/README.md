# Origo Viewer

Viewer opens the First World sculpture courtyard. [Edit the scene](#camera-and-scene-controls),
[inspect a graph](#graph-inspector), [profile a frame](#interactive-profiler) or
[investigate a submission](#investigate-a-submission).

## Build and run

On Windows, run `.\open-vs.bat viewer` from the repository root and press **F5**.
This opens a separate Visual Studio workspace with `origo-viewer` as the startup project.
In the full solution, double-click **Courtyard** in [Origo Hub](../hub/README.md).

### Standalone application

Use the [Windows requirements](../../README.md#windows-requirements) and PowerShell 7.4
or newer. Start at the repository root. The application directory can also be a
separate copy of `apps/viewer`. Set `$source` to that directory and `$engine` to
the absolute path of the matching Origo checkout. Use fresh build and install
directories for each configuration and feature set.

```powershell
$engine = (Resolve-Path .).Path
$source = "$engine/apps/viewer"
$build = "$engine/build/viewer-standalone"
$install = "$build/install/Develop"
$viewer = "$install/origo-viewer.exe"
& {
    $ErrorActionPreference = 'Stop'
    $PSNativeCommandUseErrorActionPreference = $true
    cmake -S $source -B $build -G "Visual Studio 18 2026" -A x64 `
        "-DORIGO_SOURCE_DIR=$engine" "-DCMAKE_CONFIGURATION_TYPES=Debug;Develop;Release" `
        "-DCMAKE_USER_MAKE_RULES_OVERRIDE_CXX=$engine/cmake/Develop.cmake" `
        "-DCMAKE_MAP_IMPORTED_CONFIG_DEVELOP=Develop;RelWithDebInfo;Release;"
    cmake --build $build --config Develop --target origo-viewer
    cmake --install $build --config Develop --prefix $install
    & $viewer --help
}
```

Use `Visual Studio 17 2022` with VS 2022. The Viewer is the startup project.
This top level selects the engine components and disables built-in applications
and engine tests. It uses the native shader compiler by default. To supply a
compatible host tool instead, set `ORIGO_BUILD_SHADERC=OFF` and
`ORIGO_SHADERC_EXECUTABLE` to its absolute path. Use `BUILD_TESTING` for
[application tests](tests/README.md#standalone-application-tests).
For D3D12 validation add `-DORIGO_DEPLOY_D3D12_DEBUG_LAYER=ON` at configure time.

The examples below use the installed `$viewer`. Run it without arguments to open
the courtyard. To keep using the engine workspace, follow the
[engine build instructions](tests/README.md#build-and-run).

Vulkan is the default when built, otherwise D3D12.
Run `& $viewer --backend d3d12 --list-adapters` to list devices for that backend.
Pass `--adapter <uuid>` or `--adapter luid:<16 hex digits>` with the same backend to
select one. The ID must be unique even among rejected candidates.

Keep `shaders/SceneShaders/`, `shaders/DevtoolsOverlay/` and the D3D12 deployment
(if built) beside the executable. For an offscreen-only build, use a fresh directory
and add `-DORIGO_BUILD_VIEWER_WINDOW=OFF`. Keep Hub disabled. This build needs only
the scene shaders and the selected backend. Supply an explicit action such as
`--list-adapters` or [capture a fixed shot](#fixed-shots-and-offscreen-capture).

### Use the courtyard in another host

For a host that already adds Origo, add only the [shared target](shared/CMakeLists.txt).
The following example uses absolute source paths, a host-provided shader compiler or
`ORIGO_BUILD_SHADERC=ON`, and at least one graphics backend. Set backend and window
options before the engine. Here the host only renders offscreen.

```cmake
set(BUILD_TESTING OFF)
set(ORIGO_BUILD_VIEWER OFF)
set(ORIGO_BUILD_HUB OFF)
set(ORIGO_BUILD_FOUNDRY OFF)
set(ORIGO_BUILD_FOUNDRY_WINDOW OFF)
set(ORIGO_BUILD_GEOMETRY ON)
set(ORIGO_BUILD_RENDER ON)
set(ORIGO_BUILD_RENDERGRAPH ON)
set(ORIGO_RHI_WINDOW NONE)
add_subdirectory("${ORIGO_SOURCE_DIR}" engine EXCLUDE_FROM_ALL)
add_subdirectory("${VIEWER_SOURCE_DIR}/shared" courtyard EXCLUDE_FROM_ALL)
add_executable(host Main.cpp)
target_link_libraries(host PRIVATE origo::viewer_shared)
origo_deploy_scene_raster(host)
if(ORIGO_ENABLE_D3D12)
    origo_deploy_agility_sdk(host)
endif()
```

The host chooses the launch directory, reads the six direct raster programs in
`ORIGO_SCENE_PROGRAMS` order from `origo::viewer_shared` and creates its own session.
The [raster deployment helper](../../src/app/tests/README.md) generates
`SceneRasterPrograms.h` and places the files under `SceneShaders/` beside the executable.
The Windows Viewer also deploys its Work and Mesh programs and, for a window, ImGui.

```cpp
#include <origo/viewer/OrbitCamera.h>
#include <origo/viewer/ViewerScene.h>

using namespace origo::viewer;
const auto shot = CourtyardShot::Overview;
auto scene = ViewerScene::CreateCourtyardForShot(shot);
auto camera = OrbitCamera::ForCourtyardShot(shot);
const auto request = scene.MakeViewRequest(camera, kCourtyardShotExtent);
```

Keep the scene alive for the session. The host handles raw events, timing, device,
submission and presentation. After excluding UI input, apply each operation once.
`Orbit` takes horizontal and vertical pixel deltas. `Pan` takes the same units and
the height of the displayed image. `Zoom` takes signed steps. `Reset` restores
the initial pose, including any target offset. The fixed Overview centers the
courtyard. Only the interactive Windows host requests space for the property panel.

Use `SetAnimationTime` for deterministic sampling or `AdvanceAnimation` with elapsed
seconds while playing. Reset the time and drag baselines on interruption.
`MakeViewRequest` takes the scene extent and leaves the camera and animation unchanged.
Attach optional observations to the returned request. Retry pending work with its
original inputs and settle any acquired image before reuse. Redrawing after an
output failure must not apply the same edit or camera operation again.

## Camera and scene controls

| Action | Control |
|---|---|
| Orbit | Left-drag in the viewport. |
| Pan | Middle- or right-drag. |
| Zoom | Scroll over the viewport. |
| Restore the initial view | **Reset camera** |
| Change the scene resolution | Choose **Native**, **960x540** or **800x600** under **Inspect graphs**. |
| Edit a sculpture | Select it in the list, edit its position and click **Apply**. Toggle **Raster enabled** or change section colors. |
| Compare base colors | Clear **Directional light**. |
| Check an edit on the GPU | Click **Read GPU** to request fresh probe results. |

The amber block turns once every 16 seconds. Selecting it pauses the rotation while you
edit. Selecting another instance resumes it unless **Animate sculpture** is off.
Launch with `--animation-time 2` to start paused at two seconds.

For a simple edit, run `& $viewer --raster-fixture`. Select **Right**, set **X** to `5`
and click **Apply**. The edit uploads 112 bytes. The GPU reports `(6, 2, 3, 1)` for
Right while Left stays at `(-1, 2, 3, 1)`.

**Native** follows the current output size. The fixed presets change the camera
aspect and scene attachments on the next view. The window keeps its target
size and centers the complete image with opaque black bars as needed.
Text and controls stay at target resolution. Camera gestures start inside
the image and outside the controls. A preset that would shrink either axis
is unavailable. If a resize makes the selected preset too large, the Viewer
reports native output and resumes the preset when it fits again.

To check the handoff, use a 1280x720 client with `--raster-fixture` and
`--window-diagnostics`. With no edits, select **960x540**, then **Native**.
Match each publication point and color revision to its window output. Expect
one generation throughout the switch and no `window-rebuild` events. With
**800x600**, the scene covers columns 160 through 1119 and the panel can
cover part of the left bar. Compare the [offscreen checks](../../src/render/tests/standalone/README.md#scene-resolution)
for exact pre-overlay colors.

## Rendering options

### Select the courtyard producer

Direct is the default. It draws sections with directional light. Use
`--directional-light off` for a base-color reference. Choose `--scene-producer mesh`
for the single-bucket visibility and base-color resolve path. Mesh defaults to light
off and rejects `--directional-light on`. The window keeps this selection for the
session. The raster fixture and built-in checks use their own rendering settings.

```powershell
& $viewer --scene-producer direct --directional-light off --courtyard-shot overview
& $viewer --scene-producer mesh --courtyard-shot overview
& $viewer --scene-producer mesh --mesh-capacity 8 --geometry-work 8
```

Mesh uses frustum culling and space for 25 sections by default.
`--mesh-capacity <sections>` explicitly limits that space to 0 through 25. Zero
clears the image without drawing. A partial list can omit different sections on
successive frames. Offscreen repeat capture requires full or zero capacity.
[Work collection](#inspect-generated-geometry-work) must use the same capacity
when requested. Pausing it or exhausting the observation budget leaves the
selected rendering path active.

Viewer requests Mesh support during adapter selection and device creation.
A failed creation, missing support or a mismatched shader stops the run. Inspect
`mesh-candidate` for rejection reasons and the `device` event for enabled limits.
Keep the executable with its own shader deployment. The compiler writes fresh
outputs before the build records each container's SHA-256 outside the generated
directory. The Viewer checks all 18 scene programs against those records before
deployment. A build-only tool opens the verified copies and records their FNV-1a
checksums in the host for detecting stale files.
A Mesh run checks the six raster, three Compact and five Mesh programs it loads,
plus four more for Detailed inspection. Direct can still run with its six normal
programs when inspection is off.

Rebuild the Viewer after a failed or interrupted build. A changed generated
container triggers recompilation even at the original timestamp. A changed
launch copy only needs redeployment. Standalone installation checks its inputs
again and refuses a missing or mismatched generation record. Install only after
a successful build. These checks rely on the build's compiler and digest
directory remaining trusted. See [program integrity checks](tests/README.md#producer-selection-and-deployed-programs).

Window diagnostics and offscreen records identify Mesh with `sceneProducer`.
`directDraws` and `directTriangles` count only direct geometry. The `mesh` object
reports capacity, culling, possible truncation and zero or one recorded indirect
command per frame. GPU group and triangle counts remain `null`. Fixed-shot
benchmarks also report `indirectDrawsTotal` for the measured batch. Direct keeps
its previous record fields. The measurement reports and `--capture-submissions`
require Direct. Use window diagnostics or fixed-shot offscreen capture to inspect
Mesh commands.

### Window frame pacing

The default is `--window-fps 60 --vsync on`. These window-only settings are independent.

- `--window-fps 30` limits frame starts to 30 Hz. Use any positive integer or `uncapped`.
- `--vsync on` requests FIFO. `--vsync off` requests Immediate and allows tearing.
  For Immediate, Vulkan requires surface support and enabled present fences, and DXGI
  requires tearing support. Viewer reports an unsupported request without switching
  modes or adapters.

Input wakes the window without advancing the next frame. Minimizing pauses drawing
and animation while pending submissions settle. See [frame pacing checks](tests/frame-pacing.md).

### Fixed shots and offscreen capture

`--courtyard-shot` selects `overview`, `reverse` or `reverse-edited` without the editing
panel. Add `--capture-offscreen` to save the image without opening a window.

```powershell
& $viewer --courtyard-shot overview --capture-offscreen "$build/overview.ppm"
```

### Inspect generated geometry work

By default Viewer draws the scene without collecting geometry work. In a window or
an offscreen shot, add `--geometry-work` with one of these values.

| Value | Result |
|---|---|
| `auto` or `8` | Statistics with automatic capacity or a limit of eight items. |
| `detailed:auto` or `detailed:8` | A reference list, compact list and per-item GPU checks. |

Explicit limits range from 0 to 25 for the courtyard or 0 to 4 for the raster fixture.
Toggle **Statistics** or **Detailed** in the window to pause or resume collection.
**Follow item** tracks an instance generation and section across list reordering. An item
missing from a truncated list may still be visible. Collection never changes the direct draws.
`--work-budget <bytes>` limits outstanding readbacks. `BudgetFull` means counts are unknown.

For a lit Direct offscreen shot with Detailed collection, add `--export-detailed <new-directory>` to save each
delivery for the [offline reader](../../src/devtools/capture/packages.md#archive-viewer-detailed-work).
See [geometry work and readbacks](live-capture.md#geometry-work-and-readbacks) for
deferred collection and one-time requests.

## Developer tools

### Graph Inspector

Enable **Inspect graphs** for continuous inspection and a GPU probe. Choose **Output source**
to find the scene submission that produced the last output color. For a single graph,
use **Record next graph** in the Profiler.

### Interactive profiler

The Windows presets include the Profiler. Recording starts off. Open **Profiler** beside
the scene name, choose **Recording**, select channels and click **Apply recording**.
**Selected** accepts one exact pass name per graph. **Stop** keeps the recorded history.

To start recording at launch, use `--profile-window` with `cpu`, `graph` or `all`.
This example includes pass timings and Detailed geometry work.

```powershell
& $viewer --profile-window all --geometry-work detailed:8 --animation-time 0
```

- Click a summary row to hold its source operation. Right-click to inspect its peak.
  **Expand** shows up to 1,024 operations. Switch to **Host Time** to see stalls.
- Drag to select, step with the arrow keys, zoom with the wheel and pan with the middle
  button. **Freeze** keeps the selected cutoff. **Live** follows new operations.
- **CPU** shows elapsed and self time. **Observation** shows host intervals and event
  waits. **Counters** lets you pin up to three counters. **Work** shows counts and
  capacity. **Identity** links the scene to its output and presentation.

#### From a pass time to its commands

1. Hold a sample and open **Scene GPU** or **Output GPU**. Use **Focus details** for
   more space. In narrow windows, switch between **GPU times** and **Inspect graph**.
2. With recording on, click **Record next graph**, then **Jump** to the next eligible
   execution. The original sample stays selected until you jump. **Release** drops the
   extra reference.
3. In **Scene GPU**, select **Consume work**. Use **Recorded** for dispatches and barriers,
   **Plan** for resource lifetimes and **Compare** for planned and recorded transitions.
4. Follow **Color output** or **Scene source** between graphs. **Track pass** adds a
   history track. **Time selected** changes GPU recording for the next operation.

#### Measure a window

In **Profiler → Measure**, choose the anchor, warm-up, sample count (up to 300), attempt
limit, deadline in milliseconds and required channels. **Start measurement** takes effect
on the next operation, after frame pacing and slot checks. The report requires
equal scene and output sizes. If they differ, the Viewer explains why it cannot
start and keeps drawing at your chosen resolution. Select **Native** and start
again. A fixed preset matching the output or temporarily falling back to native
size also qualifies.
Collection continues with the panel hidden. Resizing, minimizing, rebuilding the swapchain
or changing recording or work settings ends the measurement.

In **Review**, choose **P50**, **P95** or **Max** to inspect the corresponding sample.
**Missing & excluded** locates gaps. **Export JSON** saves complete or partial results.
Use a new path or leave it blank for a generated filename. Retry a blocked export before
starting another measurement or exiting. See [measurement reports](tests/profiling.md#measurement-reports-and-window-profiling).

### Investigate a submission

For local investigation, add `-DORIGO_BUILD_CAPTURE=ON` to the configure command above
and rebuild. The Windows presets enable Capture IO for files, but live investigation
requires Capture as well. Launch with `& $viewer --capture-submissions`.

Open **Investigate** and choose **Latest**, **By sequence**, **By ID** or **From profiler**.
**Hold** keeps a submission as results arrive. **Freeze** takes a snapshot at the current
cutoff. **Export frozen** saves that version in the working directory with Capture IO enabled.
The viewport continues to show the live scene.

### Share an investigation selection

Choose **Scene graph** or **Output graph** and click **Share selection**. **Save ref**
writes a reference to the selection. To preserve the evidence, export a frozen snapshot
of the same submission. A file handoff works without sharing the running Viewer.

`--capture-live` grants read access to **all eligible processes in your Windows logon**.
Leave it off for private work. See [Live capture](live-capture.md) for requests, permissions
and exports, or [return a report](live-capture.md#share-a-selection-and-return-a-report).

## Verification

See [Viewer tests](tests/README.md) for window and offscreen checks, image baselines,
profiling and device acceptance. See [Running Origo checks](../../TESTING.md) for test scopes.
