# Viewer rendering checks

Use the [Develop build](README.md#build-and-run) and [select a device](README.md#select-a-device).
Run on each enabled backend. For fixed-shot comparisons and qualification, see
[courtyard acceptance](acceptance.md).

## Window interaction

The checker drives the camera and property controls on a two-instance fixture.
It matches GPU probes to scene and output submissions, resizes twice, minimizes,
restores and closes. Each resize and restore must present a new generation.
Keep the native validation log and JSON manifest with shader and executable hashes.

```powershell
ctest @tests -R '^origo-viewer-(window-settlement|courtyard-(assembly|animation))$'
python -B apps/viewer/tests/run_window_check.py @device --window-pixels --output "$out/window"
```

`--window-pixels` samples the composed Win32 client. Native validation is required
even without pixel sampling.

Add `--courtyard` to check shared mesh residency, the ring opening and lit and
unlit colors at a fixed pose. Editing the amber block and playing and pausing
animation must update the same GPU instance without uploading geometry again.
Add `--geometry-work detailed:auto` to compare every consumed section with its
geometry and submitted pose, including all six amber sections before and after
the edit. `detailed:8` checks only the retained prefix.

## Offscreen publication

`run_offscreen_check.py` launches the Viewer with `--offscreen-check` in a separate
working directory. Use strict validation to retain a native log and evidence manifest.

```powershell
python -B apps/viewer/tests/run_offscreen_check.py @device --strict-validation --output "$out/publication"
```

The fixture publishes two instances sharing one geometry and two materials,
moves Right, then repeats without an edit. Check the `ORIGO_VIEWER` JSON lines.

- Twelve GPU probes must match submission, object IDs, colors and point transforms.
- Moving Right must upload 112 bytes. The unchanged publication must upload 0.
- Both output readbacks must match all 35 background pixels.
- Success requires explicit session and device shutdown.

Strict mode requires active validation. GPU CTest cases allow missing layers
and skip if no adapter is suitable.

## First World offscreen check

Run `--world-check` for the First World pixel fixture. It submits geometry and depth through
the scene graph, then composites and reads the 128 × 96 output in a separate submission.
It checks shared geometry, material overrides, instance and camera edits, and reverse-Z
with both draw orders. A separate lit fixture checks ambient and directional shading, mirrored
and nonuniform transforms, and interpolated normals. Reversing the light must change pixels
without a scene-table or geometry upload.

```powershell
python -B apps/viewer/tests/run_offscreen_check.py @device --world --strict-validation --output "$out/world"
```

The `origo-viewer-world-{vulkan,d3d12}` tests load `ClearGeometry.orsc`,
`Geometry.orsc` and `Composite.orsc` from `shaders/SceneShaders/`. Both window
and offscreen paths reserve 128 KiB for shared geometry, its address directory
and mesh replacement. The first draw clears the buffer and uploads each mesh once.
`origo-viewer-courtyard-work-*` checks an exact fit at 74,944 bytes and rejection
at 74,928 bytes.

## Binding inputs

```powershell
ctest @tests -V -R '^origo-viewer-(binding-inputs|world)-(vulkan|d3d12)$'
```

The world check samples the last requested probe section across a transform edit.
The binding tests use a separate one-instance scene. They collect two Detailed results
after switching geometry slots, then publish a resident checkpoint and three overrides.
Setting the default explicitly, clearing it and switching to another material must
upload 0, 0 and 32 bytes of table updates. Each edit advances acceptance once.

After producer exit the runner relocates the diagnostics and checks publication,
section selection and GPU consumption. It removes individual inputs or edits
and changes both sides of a comparison with fresh digests. These checks also
run with Capture, profiling and window support disabled.

With the Viewer window, Capture and Capture IO enabled, check the same scene via
the [execution snapshot](../../../src/devtools/capture/wire-format.md#execution-snapshot2)
path. The extended cases export two cutoffs for each of six publications, evict
the first live row before settlement, release Holds, relocate the files after
producer exit and run both readers. They check missing inputs, an edit gap and
contradictory packages with recomputed digests.

```powershell
ctest @tests -V -R '^origo-capture-snapshot-scene-(vulkan|d3d12)$'
```

CTest chooses a device automatically. For `--bindings`, `--cost` and `--check-cost`,
`--adapter $adapter` requires that device and emits its identity as a Viewer event.

To keep all twelve packages, set up validation for the backend and build the
[Release offline tools](../../../src/devtools/capture/README.md#build-the-offline-tools)
in `$io`. The producer verifies submission points and the independent sample.
The readers use disposable copies and reject mixed runs.

```powershell
$output = "$out/binding-snapshots"
python -B apps/viewer/tests/run_binding_inputs.py "$build/Develop/origo-viewer-work-tests.exe" `
    $backend "$build/Develop/shaders/SceneShaders" --adapter $adapter --snapshots $output
if ($LASTEXITCODE) { throw "Binding input check failed" }
python -I -S -B src/devtools/capture/tests/check_snapshot.py "$io/Release/origo-capture.exe" `
    "$io/capture-reader.pyz" $output --recorded-scene
if ($LASTEXITCODE) { throw "Scene snapshot review failed" }
```

## Offscreen execution receipts

The [controlled replay tool](../../../src/devtools/capture/replay.md#viewer-replay)
adds `--execution-receipts` to `--capture-offscreen` or `--measure-offscreen`.
Expect `execution-run` before device selection, then the device and runtime and
one `execution-attempt` per submit call. Measured batches buffer numeric receipts
until completion or unwind. Abrupt termination can leave only a prefix.

`origo-viewer-offscreen-retry` uses the controlled RHI device with Vulkan shaders.
It rejects a submit and separately holds one descriptor until recording fails.
Both cases must publish the same logical step once with a new operation after
cancellation. An unknown submit outcome stops the run. With profiling enabled,
the test also rejects the first measured submission after a successful warmup.
Immediate cancellation and cancellation during close set `settled` to true.
Device loss during cancellation leaves it false. All three retain the warmup
submissions and stop without a replacement member.

For explicit GPU acceptance, enable Capture IO and testing. Use a deployed
Debug Layer for strict D3D12 validation. Each invocation requires a new destination.

```powershell
cmake --build $build --config Develop --target origo-capture-replay origo-viewer-output-tests
ctest @tests -R '^origo-viewer-offscreen-retry$'
python -B -I -S tools/capture/tests/check_viewer_replay.py "$build/capture-replay-Develop.pyz" `
    --backend $backend --adapter $adapter --strict-validation --output "$out/replay"
```

The driver checks repeatability of the fixed inputs, a Detailed diagnostic,
a zero-capacity variant and, when available, two full measurement windows.
It also exercises missing hardware, an image write failure after submission,
unsettled cancellation, stale graph identities and an altered member set.
