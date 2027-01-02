# Capture tests

Run from the repository root. See [Running Origo checks](../../../../TESTING.md) for Core,
Extended and acceptance rules. The following CPU build exercises both [Capture libraries](../README.md#build-options)
without Viewer, a GPU backend or a window. Use a fresh directory.

```powershell
$build = "build/capture-tests"
cmake -S . -B $build -DBUILD_TESTING=ON -DCMAKE_BUILD_TYPE=Release `
    -DORIGO_BUILD_CAPTURE=ON -DORIGO_BUILD_CAPTURE_IO=ON `
    -DORIGO_ENABLE_VULKAN=OFF -DORIGO_ENABLE_D3D12=OFF
cmake --build $build --config Release
cmake --build $build --config Release --target all_verify_interface_header_sets
ctest --test-dir $build -C Release -L '^capture$' --output-on-failure --no-tests=error
```

## Separate builds

Repeat the CPU commands with a fresh `$build` for each configuration. Change one
option at a time.

- Set `ORIGO_BUILD_CAPTURE_IO=OFF` to test submission correlation, history,
  retention and observation with the runtime alone.
- Set `ORIGO_BUILD_CAPTURE=OFF` to test the offline tools and readers without
  the runtime.

## Archive checks

Core exercises the production exporter with controlled native records, cancellation,
an altered staged file, an existing destination, two independent readers, wrong references,
malformed and rehashed data, the maximum 64-bit completion point and a genuine pixel failure.

On Windows, `origo-capture` takes native wide paths and writes path text as UTF-8.
Run `origo-capture-replay-recipes` and `origo-capture-relocation` on a system with
a non-UTF-8 ANSI code page to exercise the command-line boundary. The tests vary
one path at a time, compare the resolved plan and package contents with ASCII
controls, and check the reported names for missing files and directories.
With the replay bundle deployed, `origo-capture-replay-contracts` also checks
the frozen inputs in a Unicode output directory before host startup.

`origo-capture-relocation` moves clear and measurement packages out of the producer
tree, removes their sources and checks both readers. With
[Viewer checks](../README.md#viewer-checks) it also moves Detailed packages.
It also interrupts a child process after staging, checks both sides of publication, retries
in a fresh directory and tests missing artifacts, cross-profile references and changed data
with updated hashes. Keep external expectations when comparing runs. A different adapter
can still produce an internally consistent archive.

## Frozen executions

Enable both Capture options and build all targets. Select retention and snapshot
tests with `ctest -R '^origo-capture-(retention|snapshot.*)$'` in the build directory
with the matching configuration. Run the host checks linked below separately.
After producer exit, both readers check relocated packages and altered links
with updated digests.

`origo-capture-snapshot` gives two publishers the same frozen Work slice.
It obstructs the final manifest link for one of them. Both readers must reject
that directory and accept the other publisher's relocated package after all
live readers have released their credits.

For the [independent graph](../../../app/tests/README.md#capture-integration),
compare four version 1 packages (pending and settled for each operation) with
three native receipts. Clear has no output. Check graph duration, timing source
and marker count independently of Profiler summaries. Pass ticks and pixels
stay outside the snapshot. Both readers must reject five contradictory copies
with recomputed digests.

The [Viewer investigation check](../../../../apps/viewer/tests/capture.md#investigation-panel)
also matches the relocated packages to the original host receipts. Keep the
native logs with both kinds of sample.

The [scene history](../wire-format.md#execution-snapshot2) tests repeat the preceding
publication's consumption without the clear edit. The chain must stop at the gap.
A subsequent edit that claims the old override as its predecessor passes individual
package checks but fails the consecutive history check.

## Offscreen clears

For Extended, enable the desired backends and Capture IO together in a test build. Build
`origo-rhi-readback-tests` in addition to the capture tests and use `ctest -L '^capture$'`.
Each enabled backend gets an `origo-capture-clear-<backend>` test. A missing automatically
selected adapter can skip that test. For explicit per-device acceptance, supply
`--adapter` and `--strict-validation` to [check_clear.py](check_clear.py)
with `--backend`, `--exe` (RHI readback), `--tool` (origo-capture) and `--reader`
(capture-reader.pyz). See [RHI validation](../../../rhi/tests/README.md#validation-evidence)
for native layer prerequisites.

## Measurement reports

`origo-capture-measurement` uses the archived single-member FIFO window even in the
CPU-only build. It checks identity, relocation, cancellation, publication, version
and size limits, damaged packages and a fully covered window stopped by its deadline.
With Viewer and Profiling enabled, also build `origo-measurement-reports` before running
`ctest -L capture`. `origo-capture-handoff` starts the producer in an empty directory,
archives its frozen reports, runs both readers and checks late results and rehashed
counterexamples against the original selections. Neither the library nor the CLI links
the producer. A change to the standalone verification rules rebuilds the Python bundle.

## Viewer Detailed work

`origo-capture-work` checks block reservations and tail initialization with two
synthetic instances in every offline test build. Include [Viewer checks](../README.md#viewer-checks)
to run `origo-capture-detailed` and `origo-capture-compare-courtyard` on real layout
expectations, including reordered reservations and invalid consumption.
The fixed reverse and overview JSON inputs stay with the registry because
`check-recipe` validates their exact digests even without a launchable host.
The Viewer supplies the diagnostic recipe with its narrower override list.
With Viewer enabled, `origo-capture-detailed-<backend>` runs the production
path. To repeat all three shots and six modes on a specific adapter, use the GPU
build and the standalone [offline tools with Viewer checks](../README.md#viewer-checks).

```powershell
$viewer = "build/gpu/Develop/origo-viewer.exe"
$tool = "build/archive/Release/origo-capture.exe"
$reader = "build/archive/capture-reader.pyz"
& $viewer --backend vulkan --list-adapters
$adapter = Read-Host 'Current adapter UUID or luid:<hex>'
python -B -I -S apps/viewer/tests/check_detailed_gpu.py `
    --viewer $viewer --tool $tool --reader $reader --backend vulkan --adapter $adapter `
    --matrix --strict-validation --output build/detailed-vulkan
```

Repeat for `d3d12` with its own adapter and output path. The matrix compares RGB with
direct rendering, checks dispatch and copy passes, verifies the original delivery
against the export, moves the package and runs both readers. Keep `results.json` and
the per-shot logs with the evidence. For fault injection use the
[Viewer tests](../../../../apps/viewer/tests/acceptance.md#recorded-shader-inputs).

## Replay and comparison

The CPU build includes `origo-capture-replay-recipes` and `origo-capture-compare`.
The [replay build](../replay.md#controlled-offscreen-replay) also checks the deployed
bundle. Run these commands from the repository root after the corresponding build.

```powershell
# CPU checks
ctest --test-dir build/capture-tests -C Release -R '^origo-capture-(replay-recipes|compare)$' --no-tests=error --output-on-failure

# Deployment only, without launching a GPU host
ctest --test-dir build/offscreen -C Release -R '^origo-capture-replay-(contracts|layout)$' --no-tests=error --output-on-failure

# Native clear and independent graph runs
ctest --test-dir build/offscreen -C Release -R '^origo-capture-replay-(vulkan|d3d12)$' --no-tests=error --output-on-failure

# Viewer retry and replay checks
$b = "build/windows-vs2026-x64"
cmake --build $b --config Develop --target origo-viewer-output-tests origo-capture-replay
ctest --test-dir $b -C Develop -R '^origo-(viewer-offscreen-retry|capture-replay-viewer-.*)$' --no-tests=error --output-on-failure
```

The layout test relocates a bundle with sibling and external files and checks
executable permissions. The source files and an outside sentinel must stay unchanged.

## Measuring CPU costs

Enable both Capture options and testing. Build `origo-observation-costs`
in an optimized configuration. Run `origo-capture-pressure` through CTest for
the allocation boundary and repeated eviction checks. The executable prints
one JSON object per process. Use fresh processes with the
[paired comparison method](../../../../apps/viewer/tests/profiling.md#capture-cost-comparisons).

```powershell
$out = Read-Host "Existing output parent"
$probe = "$build/Release/origo-observation-costs.exe"
& $probe check
& $probe index
& $probe changes
& $probe export "$out/new-package"
```

- Compare `off` with `idle` for storage setup, then `idle` with `index`
  for append, update and eviction. The trace runs 65,536 publications after
  filling 64 rows. Each has 25 Work keys. Setup precedes the timed loop.
- Compare `index` with `find`, `changes`, `page` or `hold`. Compare `hold`
  with `freeze`, then `share` with `separate` for two readers. One request
  follows every 16 publications. Divide the paired time difference by
  4,096 for an incremental cost per request. `pressure` deliberately keeps
  two readers past eviction and tests recovery. Track refusals separately.
- `one`, `two`, `conflict` and `locked` measure CPU admission and settlement
  checks with controlled receipts. No GPU commands run here.
- Pass the same settled independent graph package to `graph-find` and
  `graph-freeze`. Both run 65,536 lookups after decoding. The second also
  holds, freezes, releases and verifies the submission at each lookup.
- `export` needs a fresh directory. Stage includes encoding and file writes.
  Add only stage and publication times for total export. Keep the standalone
  encoding probe and native reopen separate. Run the isolated Python reader
  on the published package for a cross-process check.
