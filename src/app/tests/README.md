# App tests

These checks exercise the standalone frame pacer, independent RenderGraph submissions and ImGui
Inspector composition without launching Viewer or Hub. See
[Running Origo checks](../../../TESTING.md) for general build setup, Core and Extended selections,
and exit codes. Run commands from the repository root.

## Frame pacing

Windowed Viewer builds include `origo::app_pacing`. To exercise the scheduler on its own, use a
fresh directory with both graphics backends disabled. The tests pass explicit clock values and
never open a window or sleep:

```powershell
cmake -S . -B build/pacing -DBUILD_TESTING=ON -DORIGO_BUILD_APP_PACING=ON `
    -DORIGO_ENABLE_VULKAN=OFF -DORIGO_ENABLE_D3D12=OFF
cmake --build build/pacing --config Debug --target origo-app-pacing-tests all_verify_interface_header_sets
ctest --test-dir build/pacing -C Debug -R '^origo-app-pacing$' --no-tests=error --output-on-failure
```

For windowed frame pacing and presentation checks in Viewer, see
[Viewer window frame pacing](../../../apps/viewer/tests/README.md#window-frame-pacing).

## Independent graph and composition

For a standalone build, enable `BUILD_TESTING`, `ORIGO_BUILD_RENDERGRAPH` and a matching backend
and shader profile. Build `ORIGO_BUILD_SHADERC` or supply `ORIGO_SHADERC_EXECUTABLE`. Leave the
applications and RenderScene disabled. The independent test needs neither ImGui nor CPU
instrumentation. Enable `ORIGO_BUILD_PROFILING` and `ORIGO_ENABLE_PROFILING` together to also
check History delivery. In a separate build, set `ORIGO_BUILD_COMPOSITION_TESTS=ON` to test ImGui
without either application. A build that already supplies the ImGui renderer includes these checks
automatically.

```powershell
cmake --build $build --config $config --target origo-independent-graph-tests
ctest @tests -R '^origo-independent-graph'
# In the build with ImGui:
cmake --build $build --config $config --target origo-devtools-composition-tests
ctest @tests -R '^origo-devtools-composition'
python -B -m unittest discover -s src/app/tests/graphs
```

With `ORIGO_BUILD_CAPTURE=ON`, the independent tests also check the
[submission values](../../devtools/capture/investigation.md#in-process-submission-evidence)
against queue receipts. A graph with output is followed by a graph without output.
Neither has a scene. The tests reject a point from another queue with the same numeric value.
The [live index](../../devtools/capture/investigation.md#live-evidence-index) must preserve
both operations as their original timings arrive. With Profiler History enabled,
the same projection as the Viewer links each graph to its own workload and consumes
later source changes without publishing a second delivery.

Enable both Capture options to add `origo-independent-graph-snapshots-<backend>`.
The same test executable and deployed Composite shader work without Render,
Viewer or Profiler. Repeat with profiling compiled and enabled to check that only
the settled snapshots include the original History summaries.

The snapshot case submits Quadrants and its offscreen Composite. It queries and
holds that operation while both timings are pending. For the next primary only,
it requests the first Clear pass in addition to the graph interval. Clear has no
output. The run checks the selected pass and its measured interval on delivery.
Graph timings are explicitly requested even without Profiler. The archive stores
the graph duration, timing source and marker count. Pass ticks and pixel arrays
stay outside the execution snapshot.

To retain a sample, set `$shader` to the deployed `Composite.orsc` from the
CTest command and `$sample` to a new directory. Use an explicit adapter for
device qualification. Use an absolute path for the independent build in `$io`.

```powershell
New-Item -ItemType Directory -Path "$sample/exports" -ErrorAction Stop | Out-Null
& "$build/$config/origo-independent-graph-tests.exe" $shader --snapshots "$sample/exports" `
    --backend $backend --adapter $adapter > "$sample/native.log" 2>&1
if ($LASTEXITCODE) { throw "Independent graph failed" }
python -I -B -S src/devtools/capture/tests/check_snapshot.py "$io/Release/origo-capture.exe" `
    "$io/capture-reader.pyz" $sample --recorded-graph 0
```

Use `1` as the final argument for a profiled producer. The checker reopens four
packages after relocation, compares both cutoffs to the three original receipts
and tests five contradictory packages with fresh digests. The original sample
stays unchanged. CTest also runs this check with a temporary output directory.

The unsuffixed Core cases use SPIR-V on a controlled device. Backend-suffixed tests use real
submissions and RGBA8 readback. On Windows, `-window-` tests operate on a private desktop. Use
`ctest @tests -N -V -R '^origo-(independent-graph|devtools-composition)'` to get the commands with
their shader paths. To qualify one device, append `--adapter <UUID-or-LUID>` to each matching
backend command and check the native validation logs. Automatic selection can exit 77 when no
adapter qualifies; an explicit request must not skip.

Only when the desktop is available, append `--desktop-pixels` to the **Python window command** to
check the four corners and Inspector text before and after resize, restore and hiding. This puts
the window on top. A private desktop pass does not qualify those pixels.
