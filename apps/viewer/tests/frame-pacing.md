# Window frame pacing

Use the [Develop build](README.md#build-and-run) with profiling and the Viewer
window enabled. Run [device setup](README.md#select-a-device) for each backend.
For scheduler-only checks, see [App frame pacing](../../../src/app/tests/README.md#frame-pacing).

## Check the controls

Before comparing intervals, check the Viewer arguments, input path and recorded
logs. The [Python tests](README.md#without-a-build-or-gpu) also run without a build.

```powershell
ctest @tests -R '^origo-viewer-(window-arguments|window-wheel-input|frame-pacing-logs)$'
python -B apps/viewer/tests/run_frame_pacing.py @device --validate --output "$out/pacing-validation"
```

## Compare the default with explicit settings

Keep validation runs out of timing evidence. Run one process at a time on the
same deployment. The driver posts movement to the background window without
moving the desktop pointer.

```powershell
python -B apps/viewer/tests/run_frame_pacing.py @device --output "$out/default"
if ($LASTEXITCODE) { throw "Default window failed" }
foreach ($rate in "60", "uncapped") {
    foreach ($vsync in "on", "off") {
        python -B apps/viewer/tests/run_frame_pacing.py @device --window-fps $rate --vsync $vsync `
            --reference "$out/default/summary.json" --output "$out/$rate-$vsync"
        if ($LASTEXITCODE) { throw "Window check failed for $rate-$vsync" }
    }
}
```

`--reference` checks device and shader identity, the Viewer hash, courtyard
inputs and sample ranges. Check the timings and `conditions` separately.

| Request | Expected conditions |
|---|---|
| Default | Same settings as `--window-fps 60 --vsync on` |
| `--window-fps uncapped` | Null target rate. Presentation still follows the VSync request. |
| `--vsync on` or `off` | FIFO or Immediate on each generation, respectively. |

Compare presentation modes at the same rate. To repeat the original FIFO-only
checks, omit `--vsync`. The driver also accepts `--window-fps 30`.

## Read the trace

Keep `native.log` and `summary.json` together. The timing run uses CPU recording
with validation off. Compare median and P95 host intervals over 120 operations
each before, during and after pointer movement. The samples exclude transitions.

| Trace | Check |
|---|---|
| `allIntervals` | Includes warmup and transitions. Only the first operation lacks a predecessor. |
| `busyIntervals` and `frameNotReady` | Count affected intervals and individual failed slot checks, respectively. One interval can include several failures. |
| Submissions | Every scene follows the previous output and has a later matching output. `window-no-output` identifies the scene and `acquireSkip` reason (`timeout`, `not-ready` or `out-of-date`). |
| Slot waits | The first two submissions use empty slots. Each reuse needs one successful check and a retry delay per busy check in addition to the frame period. Wait counts cannot identify which message woke the host. |

Record the revision, build, driver and desktop refresh rate. Compare host
intervals, slot checks and event waits. They cannot establish display FPS.
An unsupported Immediate request must be diagnosed and recorded separately
from successful presentation. See [RHI swapchain checks](../../../src/rhi/tests/presentation.md#swapchain-checks)
for native parameters and resource retirement.

## Check handoff and measurement

Run the [Hub profiler handoff](../../hub/tests/README.md#profiler-handoff) with
`--cross-backend`. Run the [window profiler checks](profiling.md#window-profiler-checks-and-archived-exports)
under validation, then run the continuous measurement check with
`--strict-validation --frames 300 --limits` **without** `--window` or `--vsync`.
Keep the receipts, reports and native logs. Offscreen results have no window
pacing or presentation mode.
