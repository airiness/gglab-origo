# Courtyard regression and device acceptance

Use the [Develop build](README.md#build-and-run) and [select one adapter](README.md#select-a-device)
for each backend. Repeat on every required device. Use strict validation and a
fresh output root for each run. Keep the revision, build, device, driver, native
logs, manifests and first difference with the [acceptance evidence](../../../TESTING.md#acceptance).

| Goal | Checks |
|---|---|
| Test changes to cameras, rendering, Work or capture | [Offscreen matrix](#offscreen-courtyard-regression) and [shader inputs](#recorded-shader-inputs) |
| Establish a baseline on a device and driver | [Window and offscreen images](#courtyard-image-baseline) and a same-device repeat |
| Qualify a candidate against an existing baseline | [Device acceptance](#device-acceptance) |

## Courtyard image baseline

Use an active Windows desktop and leave the windows and display settings unchanged.
Capture each [fixed shot](../README.md#fixed-shots-and-offscreen-capture) at 960 × 720
from both the Win32 client and the offscreen composite.

| Shot | Camera and scene |
|---|---|
| `overview` | Front oblique view at 0 seconds |
| `reverse` | Higher view from the opposite side at 2 seconds |
| `reverse-edited` | Same as `reverse` with the amber block moved off its plinth |

Window shots disable overlays, camera input and animation. Native checks cover
submission, delivery, counts and array sizes. The Python runner independently
compares each triangle, material and vertex position.

```powershell
$baseline = "$out/baseline"
python -B apps/viewer/tests/run_courtyard_capture.py @device --strict-validation --output $baseline
if ($LASTEXITCODE) { throw "Baseline capture failed" }
python -B apps/viewer/tests/run_courtyard_capture.py @device --strict-validation `
    --reference "$baseline/manifest.json" --output "$out/repeat"
if ($LASTEXITCODE) { throw "Baseline repeat failed" }
```

The runner saves RGB8 sRGB PNGs, native logs, camera and phase inputs, submission
points, graph snapshots and executable, shader and image hashes. Unchanged repeats
must match within each path. `--reference` compares exact RGB hashes on the same
adapter and driver. Establish a separate baseline for each driver and backend.

When comparing window and offscreen images, the runner allows for composition.
At most 1% of pixels may differ by more than two channel levels, and the mean
channel difference must be at most 0.2.

## Device acceptance

Use an existing reference manifest for the selected adapter and driver. Keep the
reference separate from candidate output. A repeat of the current build only
checks repeatability. CTest may auto-select a different device.

```powershell
$reference = Read-Host "Reference manifest.json"
if (!$reference -or !(Test-Path -LiteralPath $reference -PathType Leaf)) {
    throw "Choose the matching reference manifest"
}
$acceptance = "$out/acceptance"
python -B apps/viewer/tests/run_offscreen_check.py @device --strict-validation --output "$acceptance/publication"
if ($LASTEXITCODE) { throw "Publication failed" }
python -B apps/viewer/tests/run_offscreen_check.py @device --world --strict-validation --output "$acceptance/world"
if ($LASTEXITCODE) { throw "World failed" }
python -B apps/viewer/tests/run_courtyard_capture.py @device --strict-validation `
    --reference $reference --output "$acceptance/courtyard"
if ($LASTEXITCODE) { throw "Image comparison failed" }
```

Confirm the actual adapter, driver and native validation in all three records.
Retain failures and skips separately. Offscreen evidence covers only that path.

## Offscreen courtyard regression

CTest checks all three shots for direct rendering (`origo-viewer-courtyard-capture-*`)
and full consumption (`origo-viewer-detailed-auto-*`). The other Core cases use
`--offscreen-only --check-shot` with a single shot. Each checks the initial and
unchanged publications, graphs, image and Work delivery where requested.

| Mode | Single shot in Core |
|---|---|
| Statistics 0 and Detailed 0 | `overview` |
| Detailed 8 | `reverse` |
| Deferred Detailed | `reverse-edited` |

Single-shot checks take neither `--output` nor `--reference`. Before merging,
repeat affected modes across all three shots. This matrix runs all six on the
selected device.

```powershell
$modes = [ordered]@{
    direct = @()
    statistics = @("--geometry-work", "0")
    full = @("--geometry-work", "detailed:auto")
    truncated = @("--geometry-work", "detailed:8")
    zero = @("--geometry-work", "detailed:0")
    deferred = @("--geometry-work", "detailed:auto", "--work-budget", "3248", "--work-poll-interval", "2")
}
foreach ($mode in $modes.Keys) {
    $options = $modes[$mode]
    python -B apps/viewer/tests/run_courtyard_capture.py @device --offscreen-only `
        --strict-validation @options --output "$out/matrix/$mode"
    if ($LASTEXITCODE) { throw "Capture failed for $backend $mode" }
}
```

For a profiled window, add `--profile-window` to a full window capture to record
all passes with the overlay hidden. Use the unprofiled manifest as `--reference`
to compare exact RGB on each path.

## Recorded shader inputs

With scene graph diagnostics enabled, the checker compares recorded commands
against `courtyard_reference.py`. It verifies each draw's instance, section,
first index and vertex count, plus the culling flag, capacities and bucket
version. It resolves named views through the pass access list and follows the
Work counts UAV from Clear through Append to Finalize.

Program and variant IDs are decimal strings. Commands without a registered
layout omit `inputs`. These fields belong to graph diagnostics. Frozen packages
retain the submission summary and selected Work keys.

Build `origo-rendergraph-execution-tests` and `origo-viewer`. The graph test swaps
equal-size view slots and checks that an invalid layout cannot change submission.
Each courtyard capacity below must dispatch one Finalize group.

```powershell
ctest @tests -R '^origo-rendergraph-execution$'
foreach ($capacity in 0, 8, 25) {
    python -B apps/viewer/tests/run_courtyard_capture.py @device --strict-validation `
        --offscreen-only --geometry-work "detailed:$capacity" --output "$out/inputs/$capacity"
    if ($LASTEXITCODE) { throw "Courtyard command check failed" }
}
```

Omit `--offscreen-only` on a Windows desktop to check both paths together.

The [Detailed archive checks](../../../src/devtools/capture/tests/README.md#viewer-detailed-work)
also verify the handoff after the producer exits. The invalid courtyard shader tests exercise
the same export with a bad section, a short index block, an unknown status and a wrong sequence.
To include both archive readers, pass `--archive-tool <origo-capture>` and
`--archive-reader <capture-reader.pyz>` to `run_invalid_courtyard_work.py`.
