# Viewer profiling tests

Use the [Develop build](README.md#build-and-run) with `ORIGO_BUILD_PROFILING=ON`
and `ORIGO_ENABLE_PROFILING=ON`, then [select a device](README.md#select-a-device).
Use strict validation for correctness checks. For timed runs, keep the machine
idle, validation off and the workload fixed.

| Question | Check |
|---|---|
| Are CPU scopes, counters and submission IDs correct? | [Offscreen CPU profiling](#offscreen-cpu-profiling) |
| Which operations went into a report? | [Fixed measurements](#measuring-a-fixed-set-of-submissions) and [window exports](#window-profiler-checks-and-archived-exports) |
| Can the UI inspect a real report? | [Display comparison and review](#profiler-display-comparison-and-report-review) |
| What does recording cost? | [Continuous benchmark](#continuous-offscreen-courtyard) and [recording overhead](#checking-recording-overhead) |
| Does Capture disturb the experiment? | [Measurement lock](#measurement-lock) and [Capture cost comparisons](#capture-cost-comparisons) |

## Offscreen CPU profiling

`--profile-offscreen both` emits one JSON event for each of five attempts.
The fixture publishes a scene, draws two quads, moves one, repeats without edits
and changes the view without compositing. Moving and repeating must have equal
traversal counts and instance uploads of 112 and 0 bytes respectively.

| Mode | Evidence |
|---|---|
| `off` / `reader` | Fixture only / execution keys only |
| `cpu` / `counters` | Host scopes including explicit waits / counts without clock reads |
| `profile` / `both` | Scopes and counters / same result also sent to the reader |

Match recording and submission pairs to scene and output scopes. IDs are local
to one process, run and graphics queue. A missing point means the graph has
no confirmed business submission.

```powershell
python -B apps/viewer/tests/run_cpu_profile.py @device --strict-validation --output "$out/cpu-profile" `
    --scenarios "$build/Develop/origo-viewer-profile-tests.exe"
```

`--scenarios` adds rejected edits, graph cancellation and independent submission
in a separate test executable. Omit it for the shipping Viewer alone. With
profiling compiled out, add `--removed` to verify `off`, `reader` and rejection
of CPU profiling.

## Measurement reports and window profiling

### Measuring a fixed set of submissions

Choose `cpu` for scopes and counters, `graph` to add both GPU graphs, or `all`
to include each pass body. `--benchmark-offscreen` leaves measurement disabled.
Use a new JSON filename in an existing directory.

```powershell
$report = "$out/courtyard.json"
& $viewer --backend $backend --adapter $adapter --courtyard-shot overview `
    --geometry-work detailed:auto --measure-offscreen all 2 300 1080 $report
$measurementExit = $LASTEXITCODE
if (Test-Path -LiteralPath $report -PathType Leaf) {
    python -I -B -S apps/viewer/tests/run_measurement.py --report $report
}
```

Check `$measurementExit` and the reader result independently. Preserve the
report and native log even on failure. A `.partial` file is unpublished.

The example drains two warm-up submissions, then measures 300 scenes and
their composites. Missing required GPU timings or Work stay with the original
submission and fail the run. Validation and export errors also return nonzero.

- `--profile-budget` splits bytes equally between history and snapshots
  (64 MiB total by default).
- `--profile-deadline-ms` includes warm-up. The host checks elapsed time at
  operation and collection boundaries. Expiry fails the run, seals the report
  and still drains submitted work.

#### Read the report

`--report` needs only Python's standard library and the JSON file. It accepts
`origo.measurement/3`, v2 and v1 courtyard reports with the final v1 dictionary.
Earlier v1 exports missing `ui` fail with `incomplete host dictionary`.

| Input | Single-file reader | [Offline package reader](../../../src/devtools/capture/packages.md#archive-one-frozen-measurement) |
|---|---|---|
| Successful measurement | 0 | 0 |
| Valid unsuccessful measurement | 1, prints member count, stop reason and success flag | 3 |
| Invalid evidence | 1 with a diagnostic on stderr | 1 |

Package a published v3 report to retain its Run, dictionary, membership and
history cutoff. When reviewing a report, check the following.

- **Header and definitions** identify the host, membership anchor, warm-up,
  attempt limits, required graph times and Work, value kinds and aggregations.
  Read 64-bit IDs, ticks and integer counters as decimal strings. Floats and
  booleans use JSON types. Missing or overflowing counters replace `value`
  with `unavailable`. Older reports may omit values and reasons.
- **Members** retain CPU sampling and loss, acquisition, presentation, Work,
  reuse waits and barriers. `collectedNs` uses the CPU steady clock.
  `measurement-export` reports export time separately.
- **GPU timings** distinguish admission (`issue`) from read or decode errors
  (`failure`). Reserved pages keep their domain and generation at cutoff. Check
  markers in recording order relative to graph start using the valid bit width.
  `all-commands` uses `nanosecondsPerTick` and `end-of-pipe` uses `ticksPerSecond`.
  The reader derives legacy native stages from the backend.
- **Distributions** have independent counts. Sort by value then operation ID.
  Use nearest rank for `sceneNs.p95` and match `sceneNs.p95Operation` in the
  same run and dictionary generation. Maximum selects the last member. Empty
  distributions contain only a count. Per-item costs require both measurements
  and nonzero work. Reordering members must preserve all five distributions
  and their operation IDs.

### Window profiler checks and archived exports

Check selection, panel details and the graph inspector before running the desktop scenarios.

```powershell
ctest @tests -R '^origo-devtools-(profiler-panel|profiler-details|profile-inspection|graph-inspector)$'
ctest @tests -R '^origo-viewer-measurement-reports$'
python -B apps/viewer/tests/run_window_check.py @device --profiler --geometry-work 3 `
    --window-pixels --output "$out/profiler"
```

Replace `--profiler --geometry-work 3 --window-pixels` with one scenario at a time.
Give each run a new output directory.

| Scenario | Expected behavior |
|---|---|
| `--profiler-graphs` | Linked courtyard views, one-shot graph requests and pass tracking survive hiding and reopening the panel. |
| `--profiler-measure` | Start, hidden collection, ranked members, partial results, byte-identical retry after blocked export and a CPU-only output window. The reader also checks reversed member order. |
| `--profiler-start` | Compare one-member measurements with and without a pointer message between Start and the next operation at 5 Hz with a 100 ms deadline. |

With `--window-diagnostics`, check `window-conditions` at creation and every
successful rebuild, even without profiling. Match backend and adapter to the
device and `generation` and `extent` to the output. Failure emits
`window-presentation-error` without advancing the generation.

Use `--profiler-measure` with the selected `--vsync` setting. Check
`header.workload` against the launch and the generation at measurement start.
Resizing must leave the saved conditions intact.

| Field | Expected value |
|---|---|
| `generation` and `extent` | Output at measurement start |
| `framePacing` and `targetHz` | `fixed-rate` with positive Hz or `uncapped` with null |
| `vsyncRequested` and `presentMode` | Request (`on` or `off`) and actual mode (`fifo` or `immediate`), also visible in Observation |

The [archived window test](README.md#without-a-build-or-gpu) preserves FIFO
without inferring a VSync request. Missing legacy conditions remain unknown.
Offscreen measurements omit window conditions.

#### Inspect timing and retention

Inspect `window-profile` rows and pending counts at close. The window reserves
300 members and one independent selection.

- **Starts** follow the frame slot check, polling and any swapchain rebuild.
  Poll can reclaim completed GPU timing pages before submission. A busy slot
  increments `frameNotReady` without starting another operation.
- **Intervals** include pauses and retries. `hostIntervalNs` is null for the
  first recorded operation. After warm-up the first exported member has a
  predecessor and must include its interval.
- **Host costs** for polling, presentation retries, slot checks and event waits
  accumulate separately until the next start. `hostTiming.poll` includes
  `hostTiming.profileDelivery`. The next operation receives poll counters.
  Recording changes discard unassigned counts. Compare `work.releaseReferenceVisits`,
  `work.reclaimedEntries` and `work.mergeVisits` within one definition version
  (currently 2).
- **Graphs** have a separate 8 MiB budget for up to eight records. Inspect
  `sceneGraphRetained`, `outputGraphRetained` and `*GraphBytes` at shutdown.
  Missing graphs retain timing and submission identity. Reading history must
  never trigger diagnostics or probes. `origo-devtools-profile-inspection`
  checks selection without a UI.

#### Check continuous measurement

The following check compares the four offscreen modes, exercises deadline,
budget and file errors, then minimizes, restores and closes a fixed-shot window.
Add `--vsync off` to change only the window portion. Omit both `--window` and `--vsync` on
a headless runner. The interactive `run_window_check.py` also accepts `--vsync on|off`.

```powershell
python -B apps/viewer/tests/run_measurement.py @device --strict-validation --frames 300 `
    --limits --window --output "$out/measurement-check"
```

### Profiler display comparison and report review

Leave the Windows desktop idle. `--measure-display hidden|compact|expanded`
uses a paused 1000 × 780 courtyard at time zero, all-pass recording, the same
scene tools area and held operation 60. Each process warms up 120 operations,
measures 300 and drains before export. Graph retention, extra Work observation
and interactive diagnostics stay off.

The runner starts with five hidden pairs and two balanced blocks. Pass
`--window-fps` and `--vsync` once for all three layouts. Match presentation modes
in the plan and `display-measurement` headers. Verify each import against its
producing color revision, then compare scene inputs, commands and submission
coverage across runs. Review raw logs, `noise.json` and `comparison.json`
together. Intervals describe only these blocks.

```powershell
python -B apps/viewer/tests/run_display_comparison.py @device --output "$out/display"
```

Build the [offscreen-only Viewer](README.md#build-variants) separately and
`origo-measurement-review` in the window tree. The script validates a complete
courtyard report with Work, reverses its members and drives all 15 rank buttons
in a test ImGui context using the shared panel's fields.

```powershell
$headlessViewer = Read-Host "Headless origo-viewer.exe path"
$review = "$build/Develop/origo-measurement-review.exe"
python -B apps/viewer/tests/run_report_review.py --headless $headlessViewer `
    --review $review --backend $backend --adapter $adapter --output "$out/review"
```

## Continuous offscreen courtyard

Use `--courtyard-shot overview --benchmark-offscreen 240 1000 1080` for 240 warm-up
units and 1,000 measured units at 1920 × 1080. The last argument can also be `1440`
for 2560 × 1440. A unit submits the fixed scene and then composites its color to one
of two rotating targets. The host checks completion before reusing a target and polls
the scene once per unit. It drains the queue and collects outstanding work between
batches. No screenshots, graph snapshots, per-frame logs or presentation are involved.
Optional `--geometry-work` uses the normal two-group budget and must deliver every
observation for the paired comparison.

```powershell
cmake --build $build --config Release --target origo-viewer
if ($LASTEXITCODE) { throw "Release build failed" }
$benchmark = @("--viewer", "$build/Release/origo-viewer.exe", "--backend", $backend, "--adapter", $adapter)
python -B apps/viewer/tests/run_courtyard_benchmark.py @benchmark --validate `
    --warmup 5 --frames 11 --output "$out/courtyard-check"
if ($LASTEXITCODE) { throw "Validation failed" }
python -B apps/viewer/tests/run_courtyard_benchmark.py @benchmark --output "$out/courtyard-noise"
```

The second command runs six pairs of independent processes with the same
optimized binary, alternating AB and BA. Keep validation separate. The manifest
records logs, device and artifact identities, input digest and batch totals.

From batch start, `submittedNs` measures through last output submission,
`completedNs` through confirmed completion and `collectedNs` through final
collection. Divide `completedNs` by `frames` for amortized host time per unit.
GPU duration and frame percentiles require separate measurements. Estimate
repeatability from paired differences before comparing changes.

## Checking recording overhead

In a profiling-enabled build, replace `--benchmark-offscreen` with
`--benchmark-profile <mode>`. Use `counters` or `scopes` to enable one CPU channel,
`both` to enable the two together, and `graph`, `selected` or `all` to add GPU times.
The fixed subset selects Geometry Pass and Composite scene color. Each run reports
aggregate coverage on the benchmark event. There is no measurement window or
per-operation JSON export. Compare batch clocks only when the work matches.

The host audits the last 1,024 operations after the batch clock stops. Longer
runs also check the older half of the history before reuse. Use them for bounded
storage and delivery tests. To exercise backpressure, use
`--geometry-work detailed:auto --work-budget 3248 --work-poll-interval 2`.
This defers work collection while keeping GPU timing delivery active. It changes
the workload and must be excluded from throughput comparisons.

Use `@benchmark` from the [Release benchmark](#continuous-offscreen-courtyard).
Use `--baseline` and `--removed` together to include a pre-instrumentation
Viewer and a matching build with instrumentation compiled out.

```powershell
python -B apps/viewer/tests/run_profile_qualification.py @benchmark --suite check `
    --warmup 4 --frames 16 --output "$out/profile-check"
if ($LASTEXITCODE) { throw "Preflight failed" }
python -B apps/viewer/tests/run_profile_qualification.py @benchmark --suite compare `
    --work full --blocks 5 --frames 900 --output "$out/profile-pairs"
python -B apps/viewer/tests/run_profile_qualification.py @benchmark --suite soak `
    --frames 32768 --output "$out/profile-soak"
```

The check requires strict validation. The comparison runs five Off pairs, then
two opposite orders per block. Inspect `plan.json`, `noise.json`, `result.json`
and the numbered logs together. Each interval resamples entire blocks, preserving
the paired order. An optional `--no-copy` executable must be an isolated control
that denies all readback reservations while preserving the full Detailed computation.
Its comparison includes changes to synchronization, copies and host processing.

## Measurement lock

Enable profiling, Capture and Capture IO. Under validation, compare a quiet
window with summary lookup, disallowed requests, continuous inspection enabled
before Start and a Profiler graph request. Check both warm-ups and 300 members
for extra graphs or probes, polling and timing coverage. Selection and editing
remain available. Continuous inspection resumes after unlock. Retry individual
requests explicitly, including export of the original frozen result.

The window settlement test holds a GPU probe in flight. Start must refuse
without changing the recorder. Poll must deliver the probe before a fresh
Start succeeds. Cancel pending scene and output graph requests at the boundary.

```powershell
python -B apps/viewer/tests/check_measurement_lock.py @device --output "$out/measurement-lock"
if ($LASTEXITCODE) { throw "Measurement lock failed" }
```

## Capture cost comparisons

Use `run_capture_costs.py` on Windows with a Develop build that enables Capture,
Capture IO, profiling and the Viewer window. For `offscreen` and `window` only,
pass `--removed` with an otherwise identical build from the same sources with
both Capture options off. The runner checks settings, device, binary and shader
hashes, command coverage and planned members. Keep display topology and power
policy fixed and record both separately.

| Case | Control | Comparison | Limit unit |
|---|---|---|---|
| offscreen | Capture compiled out | runtime off, same Detailed workload | percent |
| window | Capture compiled out | runtime off, fixed 60 Hz FIFO | ns |
| index | runtime off | index and submission diagnostics | ns |
| panel | index and diagnostics | open investigation panel | ns |
| graph | plain Detailed | record every scene graph | percent |
| copy | record every scene graph | also read both count headers | percent |
| once | plain Detailed | record and copy once in 900 scenes | percent |

Run `check` in Develop with validation, then calibrate and measure without it.
Choose the block count and investigation threshold before measurement. This
example uses ten blocks and 5%. Use `--config Release` for Release timing.
Success confirms the comparison completed. Review the threshold separately.

```powershell
$common = @("--case", "copy", "--backend", $backend, "--adapter", $adapter, "--build", $build)
foreach ($phase in "check", "calibrate", "measure") {
    python -B apps/viewer/tests/run_capture_costs.py @common --phase $phase `
        --blocks 10 --limit 5 --output "$out/copy-$phase"
    if ($LASTEXITCODE) { throw "Capture comparison stopped in $phase" }
}
```

`plan.json` records both modes and their order. The first timed phase repeats
one mode. Each process writes a numbered JSON record beside its native log
or window directory. Recompute `result.json` from those records in index order
with `capture_pairs.compare(rows, "metricNs", blocks)`. Keep aborted attempts
separate and preserve all slow runs.

### Window timing

Use the [pacing runner](frame-pacing.md#compare-the-default-with-explicit-settings)
with `--window-fps 60 --vsync on`. Run the control, `--capture-submissions`
(index and diagnostics) and `--panel` (also open the investigation panel).
Validate each mode with `--validate` before timing it without that flag.
Include native log costs. Check the full trace for missing outputs, retries
and waits. Compute nearest-rank P95 over all three 120-interval samples
combined. Averaging segment percentiles gives a different statistic.

### Scene-only timing

Use the Develop work test and scene shaders from the same deployment. Check
the emitted adapter. Set the environment separately for each process, following
`viewer_test_support.validation_environment(backend, True)` for `--check-cost`
and `viewer_test_support.measurement_environment()` for `--cost`. The flag
only controls traversal to count commands, barriers and resources.

```powershell
$bin = "$build/Develop"
# With strict validation
& "$bin/origo-viewer-work-tests.exe" $backend "$bin/shaders/SceneShaders" --check-cost copy --adapter $adapter
```

Run the timed process separately after disabling validation and debugger injection.

```powershell
& "$bin/origo-viewer-work-tests.exe" $backend "$bin/shaders/SceneShaders" --cost copy --adapter $adapter
```

Use `base` for plain Detailed, `graph` for every graph, `copy` to add two
count copies and `once` for one graph with both copies on measured scene 451.
Each process warms up 120 scenes and collects 900 with two slots, without
composition or presentation. Check 25 effective items, check count and raster totals.

`Scene cost` reports scene count, cumulative nanoseconds to last submission,
completion and collection, deliveries, extra copies, dispatches, barriers,
capture barriers, resources and occupied slot reuses. The four graph counters
are unmeasured in timing runs.

For continuous `graph` and `copy` checks the work test also emits a
`Scene barriers` row per submission after collection. Each row gives the sequence,
total barriers and observation barriers, then the transient buffer names, physical
allocation IDs, barrier counts and source scopes at the first compute write.
`W` denotes a compute UAV write, `R` a compute shader read and `C` a copy read.
`run_capture_costs.py` follows the last role of each allocation across all 120
warm-ups and 900 measured scenes. A newly allocated buffer has no prior use.
On reuse, every previous source must be present exactly once, including when
two compatible buffers trade roles. Check both sides of each count copy.
Only the measured rows contribute to the batch total. A fully reused graph has
39 barriers (43 with both copies). Do not multiply that count by the batch length.
The single `once` recording still requires all 43 barriers. Keep the raw rows
when comparing workloads and report any change in allocation history separately.

### Paired comparisons

Use `capture_pairs.compare(rows, metric, blocks)` for process measurements.
Each row needs a zero-based `index`, a `side`, an identical `workload` value
for the business work, and a positive numeric metric. Run an identical pair
first, then fix the plan and the limit before measuring each change. Alternate
ABBA and BAAB blocks of four new processes. Keep hashes, settings, raw traces
and the actual extra work alongside the rows. The estimator reports B minus A,
percent change relative to A, both orders, and 95% intervals from 10,000
whole-block samples. For continuous rendering use time through completion
divided by the number of units. Keep submission and collection spans separately.
