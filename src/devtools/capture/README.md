# Capture

## In-process submission evidence

`ORIGO_BUILD_CAPTURE` defaults to OFF and is independent of `ORIGO_BUILD_CAPTURE_IO`.
The CPU library `origo::capture` exposes [Submission.h](include/origo/capture/Submission.h).
One value links a primary graph to an optional output on the same graphics queue.
Hosts verify queue ownership with `origo::graph_capture` and forward the original
Work and timing deliveries. The value owns no GPU resources or history.
See the [independent graph](../../app/tests/README.md#independent-graph-and-composition)
and [Viewer checks](../../../apps/viewer/tests/README.md#submission-evidence).

For the CPU checks alone, run from the repository root in a fresh build directory.

```powershell
cmake -S . -B build/submissions -DORIGO_BUILD_CAPTURE=ON -DORIGO_BUILD_CAPTURE_IO=OFF -DORIGO_ENABLE_VULKAN=OFF -DORIGO_ENABLE_D3D12=OFF -DBUILD_TESTING=ON -DCMAKE_BUILD_TYPE=Release
cmake --build build/submissions --config Release --target origo-submission-tests origo-evidence-index-tests origo-retention-tests origo-observation-tests all_verify_interface_header_sets
ctest --test-dir build/submissions -C Release -R '^origo-capture-(submission|history|retention|observation)$' --output-on-failure --no-tests=error
```

## One-shot Work observation

[WorkObservation](include/origo/capture/WorkObservation.h) is a host-thread ledger
for one attempt in one Run. The first adapter upgrades Statistics to Detailed
without changing capacity or culling. A group holds up to eight readers and one
shared prefix of up to 64 keys. Reader IDs are nonzero and local to that group.
Items are borrowed until the ledger is destroyed. A reader requiring a longer
lifetime can use the [live evidence index](#live-evidence-index) to hold a submission.

1. Use `Check` for a read-only estimate. `Request` registers a reader in fixed storage.
   Reinspect the actual session and call `Seal` immediately before recording. Only
   a true result authorizes an upgrade. A required companion may veto its own
   reader. The host resolves a single identical companion for all interested readers
   and returns an unused provisional reservation when `NeedsCompanion()` is false.
   If the producer reserves storage during recording preflight, pass
   `RequiresCompanionForWork()` with the request. A true value allows the producer
   to restore Statistics on refusal before acquiring a command list. Otherwise
   keep Detailed for independent or partial readers. Report the final refusal
   through `RejectCompanion` before binding any surviving readers to the receipt.
   After submission use `Other` to deliver success or failure at the bound point.
2. `Refused` retains a graph for a same-batch retry. Only `Submitted` binds a receipt.
   Use `Abort(true)` until cancellation is confirmed by `Cancelled`. Uncertain
   execution calls `Isolate` without requiring a diagnostic allocation.
3. Advance deadlines on the same monotonic clock as the deliveries. Forward
   each final Work and companion result once, including failures, even after
   the last reader leaves. A producer retry transfers nothing. Each reader
   records a failure as soon as that item arrives, even while waiting for
   another item. Expiry and isolation mark only undelivered items as
   `Expired` and `Unknown` respectively. Publication succeeds or fails for
   each requesting reader independently.
4. The producer owns physical storage. Report its last use per queue, including
   later accesses. `Retire` requires all completions, no borrowers and both
   deliveries settled. Command cancellation and device faults remain the
   producer's responsibility.

See the [Viewer recipe](../../../apps/viewer/tests/README.md#one-shot-work) for the
single graphics queue adapter and the controlled companion cases.

## Live evidence index

[EvidenceIndex](include/origo/capture/EvidenceIndex.h) covers the submissions a host
actually publishes in a single Run. Construct it before observing. Its fixed reserve
includes the index, entries, change ring and slot owners. The optional Work array
has a separate byte limit. A bad budget or allocation failure fails construction.
All subsequent index operations use caller buffers or the reserved storage.

- Append primary graphs in increasing operation order. Update a known identity only
  when a delivery advances. Eviction follows execution order even for late results.
  Hosts keep accepted in-flight deliveries independently of this rolling window.
- Call `Browse({index.Head(range)}, rows)` with an inclusive operation range. Continue
  with the returned `next` while `more` is true. Restart a stale scan at a new head.
  `evictedThrough` bounds lost history. Holes do not imply an execution happened.
- Save the scan cutoff and call `Changes(cutoff, events)` for later notifications.
  Continue with `Changes(page.next, events, page.cutoff)` to finish a fixed interval.
  A gap requires a new scan. Notifications identify changes to the live view.
  They do not pin old versions. A profile gap invalidates all previous profile links.
- `Find` borrows until the next mutation. `ReadWork` copies a slice of the original
  effective prefix by primary identity and offset. A zero count is valid. An absent,
  expired or oversized prefix leaves the submission and its counts queryable.

With both runtimes enabled, the host uses `origo::profile_projection` to join the
visible Profiler summaries at a publication boundary. Source generation and position
identify a publication or a marked recovery cutoff. The host forwards the original
Work, presentation and timing results once. Queries never poll, submit or request data.

## Hold and Freeze

Configure a separate `RetentionBudget` when constructing the live index. The default
leaves retention disabled. `Hold(primary, {first, count})` selects one visible execution
and at most that many Detailed keys starting at a zero-based offset. The default
selection retains the summary and any selected scene evidence without Work keys.
A Hold accepts the original deliveries after
live eviction. It never restores the live row or starts another observation.

At a host boundary, finish projecting the available source changes before calling
`Freeze(key)`. Each successful call returns a move-only [reader](include/origo/capture/Retention.h)
with its own immutable version. Later deliveries change only the Hold. Call `Share()`
to give another reader the same version. Each reader costs one credit. Versions
share the selected payload. Keep a reader alive while borrowing its fields or
item span. Call `Release(key)` when done receiving deliveries, including on errors.
Readers remain valid after the Hold and index are gone.

- The preallocated pool limits Hold slots, immutable versions, reader credits,
  items per Hold and total storage. Active bytes count a reserved selection once
  and each occupied version once. The last reader of a shared range returns the
  slot. Releasing credits makes storage reusable inside the pool.
- Inspect `HoldResult::failure` or `SnapshotReader::Failure()` for a disabled pool,
  an invalid or expired identity, an oversized range or temporarily busy storage.
- Link the exporting host to `origo::capture_io` separately. Pass a live reader's
  `*reader` to `StagedPackage::StageSnapshot` and publish with `Publish()`. Staging
  copies all selected data. The caller can then release the reader before publishing.

With both Capture options enabled, `origo-capture-snapshot` gives two publishers
the same frozen Work slice. It obstructs the final manifest link for one of
them. Both readers must reject that directory and accept the other publisher's
relocated package after all live readers have released their credits.

## Offline capture packages

Use `origo-capture` to archive a published measurement window, Viewer Detailed delivery
or two-clear RHI run. Use the C++ staging API for a frozen execution.
Take the directory and `capture-reader.pyz` to a machine with Python 3.8 or newer.
The reader uses the standard
library and the bundled measurement, courtyard, Vulkan, D3D12 and teardown checks. It launches no
subprocesses and needs no checkout, original build, driver, UI or network.

## Build and test

`ORIGO_BUILD_CAPTURE_IO` defaults to OFF outside the Windows development presets.
Both `windows-x64` and `windows-vs2026-x64` enable it. In `open-vs.bat all`, find
`origo-capture` and `origo-capture-reader` next to `origo-shaderc` under **Tools**.
Building `origo-capture` builds the library under **Engine/DevTools** and generates
`capture-reader.pyz` alongside the build cache. The test project is under **Tests/DevTools**. The Viewer
filter follows [Viewer and test dependencies](../../../apps/hub/README.md#verification)
and leaves the offline tools out.

The C++ library exposes [Package.h](include/origo/capture/Package.h) through
`origo::capture_io`. It uses the project's pinned nlohmann JSON dependency privately
and Windows CNG or OpenSSL Crypto for SHA-256. The top-level reader bundle and tests
need Python. For an independent CPU build, run these commands from the Origo root
with a fresh build directory.

```powershell
cmake -S . -B build/archive -DORIGO_BUILD_CAPTURE_IO=ON -DORIGO_ENABLE_VULKAN=OFF -DORIGO_ENABLE_D3D12=OFF -DBUILD_TESTING=ON -DCMAKE_BUILD_TYPE=Release
cmake --build build/archive --config Release --target origo-capture-tests all_verify_interface_header_sets
ctest --test-dir build/archive -C Release -L capture --output-on-failure --no-tests=error
```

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

To test frozen executions, enable both Capture options and build `origo-snapshot-tests`
and `origo-retention-tests` along with the CPU test targets above. With a windowed Viewer,
also build `origo-viewer-window-tests`. Run `ctest -R '^origo-capture-(retention|snapshot.*)$'`
with the build directory and configuration. The tests exit the producer, relocate
each package and check both readers, including altered links with updated digests.

`origo-capture-relocation` runs without a backend. It moves passing and failing packages of
all three profiles out of the producer tree, removes their sources and checks both readers.
It also interrupts a child process after staging, checks both sides of publication, retries
in a fresh directory and tests missing artifacts, cross-profile references and changed data
with updated hashes. Keep external expectations when comparing runs. A different adapter
can still produce an internally consistent archive.

For Extended, enable the desired backends and Capture IO together in a test build. Build
`origo-rhi-readback-tests` in addition to the capture tests and use the same CTest filter.
Each enabled backend gets an `origo-capture-clear-<backend>` test. A missing automatically
selected adapter can skip that test. For explicit per-device acceptance, supply
`--adapter` and `--strict-validation` to [check_clear.py](tests/check_clear.py)
with `--backend`, `--exe` (RHI readback), `--tool` (origo-capture) and `--reader`
(capture-reader.pyz). See [RHI validation](../../rhi/tests/README.md#validation-evidence)
for native layer prerequisites.

`origo-capture-measurement` uses the archived single-member FIFO window even in the
CPU-only build. It checks identity, relocation, cancellation, publication, version
and size limits, damaged packages and a fully covered window stopped by its deadline.
With Viewer and Profiling enabled, also build `origo-measurement-reports` before running
`ctest -L capture`. `origo-capture-handoff` starts the producer in an empty directory,
archives its frozen reports, runs both readers and checks late results and rehashed
counterexamples against the original selections. Neither the library nor the CLI links
the producer. A change to the standalone verification rules rebuilds the Python bundle.

## Fixed offscreen replay recipes

Use the CPU-only `origo-capture` from the build above. Neither command launches a
host, opens a device, publishes an archive or allocates a Run ID. The input is a
separate command-line argument. No path, executable, command or flag is taken
from the recipe. A check reads regular, unlinked files of up to 256 KiB each.
It never writes back to them.

```powershell
$tool = "build/archive/Release/origo-capture.exe"
$recipes = "src/devtools/capture/recipes"
& $tool list-cases
& $tool check-recipe "$recipes/courtyard-replay.json" "$recipes/reverse.json"
ctest --test-dir build/archive -C Release -R '^origo-capture-replay-recipes$' --no-tests=error --output-on-failure
```

`list-cases` returns `origo.replay-cases/1`. Each item gives an input name for
discovery, the capabilities for its default observations and a recipe template.
Add `conditions` to the template. Use [this example](recipes/courtyard-replay.json)
for the field names. Its adapter is illustrative. Replace it with the actual
identifier before checking deployment conditions. All cases currently have
`caseVersion` 1.

| Case | Fixed input | Cutoff and observations |
|---|---|---|
| `offscreen-clear` | [red-cyan.json](../../rhi/tests/recipes/red-cyan.json) | Two 7 × 5 color readbacks in submission order |
| `independent-graph` | [quadrants-clear.json](recipes/quadrants-clear.json) | Two primary graphs, 97 × 61. Quadrants with Composite, then Clear without output. Graph timing and the first Clear pass |
| `viewer-courtyard` | [reverse.json](recipes/reverse.json) | Initial and unchanged publications at 960 × 720, color and both graph records, Statistics or Detailed, capacity 8 |
| `viewer-measurement` | [overview.json](recipes/overview.json) | Two warmup publications, then 300 measurement members at 1920 × 1080, all timings and Statistics with automatic capacity |

The `origo.replay/1` template fixes the start, ordered dependency IDs, input
SHA-256, observation choices, cutoff domain and count, and criterion. Both the
request and the registry must match the SHA-256 of the original input bytes.
Changing the input and recomputing the request digest cannot redefine a case.
The JSON parser rejects duplicate fields. Unknown fields and unregistered
versions are errors. Counts and capacities require unsigned JSON integers.

- Set `conditions.backend` to `vulkan` or `d3d12`. Use a lowercase
  `luid:<16 hex digits>` or, on Vulkan, a lowercase dashed UUID.
  `binding` is `none` for the clear case and otherwise `VulkanMutableV1` or
  `D3d12DirectV1` for the corresponding backend. Set `configuration` to
  `Debug`, `Develop` or `Release`. Only `fallback: "none"` is supported.
- `allow` can narrow the registered override list. `original` requires empty
  `overrides`. The courtyard also accepts `observations.inspection` set to
  `detailed` in the baseline. A `diagnostic` request can upgrade `statistics`
  to `detailed` and requires `work-detailed`. A `variant` can change
  `configuration` and, for the courtyard, `capacity` from 8 to another integer
  in [0, 25]. No-op changes, mixed modes and undeclared overrides fail.
- Optionally add `--environment FILE`. An `origo.replay-environment/1` file
  contains only `schema`, `conditions`, `dependencies` and `capabilities`.
  The conditions must match the resolved plan. Both name arrays must contain
  all required IDs without duplicates. For the example above use the same
  conditions and dependencies as in the recipe and supply `color-readback`,
  `graph-diagnostics`, `work-statistics` and `work-detailed`.

A check writes one `origo.replay-check/1` JSON object to stdout. Exit 0 returns
the original recipe, its digest and the resolved plan. `environment` is
`not-checked` or `matched-declaration`. Matching declarations cannot prove
that a binary, shader, adapter or historical run is available or compatible.
A rejection exits 1 with a code and the offending field or missing requirement.
Bad command syntax exits 2. `execution` is always `not-started` in a check.
The existing `inspect` and archive readers still verify recorded evidence separately.

## Controlled offscreen replay

Build `origo-capture-replay` in a native top-level test build with Capture IO
and at least one GPU backend. The clear host uses the RHI readback checks.
For the independent graph, also enable Capture, RenderGraph and the shader
compiler with a compatible shader profile. Profiling is optional. Offline builds
with both backends disabled keep the reader and recipe checker.

Controlled replay requires `Debug`, `Develop` or `Release`. For a single-config
generator set `CMAKE_BUILD_TYPE` explicitly. Other configurations omit the
replay bundle and its host tests. Offline recipe checks remain available.
An external runtime directory may be outside the build tree. On Windows keep
all deployed files on the same drive as the bundle so their paths stay relative.

Run `ctest --test-dir <build> -C <config> -R '^origo-capture-replay-(contracts|layout)$' --output-on-failure --no-tests=error`
to check deployment without starting a GPU host. The layout test moves a
bundle with sibling and external files into an isolated directory, checks
the executable permissions and verifies that the source files and an
outside sentinel are unchanged.

The following PowerShell 7 example uses Vulkan and a fresh output directory.
Select a UUID or LUID from the adapter listing on the target machine. Use
lowercase hex digits and prefix a LUID with `luid:`.

```powershell
$b = "build/offscreen"
cmake -S . -B $b -DBUILD_TESTING=ON -DORIGO_BUILD_CAPTURE_IO=ON -DORIGO_BUILD_CAPTURE=ON -DORIGO_BUILD_RENDERGRAPH=ON -DORIGO_BUILD_SHADERC=ON -DORIGO_ENABLE_VULKAN=ON -DORIGO_ENABLE_D3D12=OFF -DCMAKE_BUILD_TYPE=Release
cmake --build $b --config Release --target origo-capture-replay
& "$b/Release/origo-rhi-readback-tests.exe" --backend vulkan --list-adapters
$adapter = Read-Host "Adapter UUID or luid"
$cases = (& "$b/Release/origo-capture.exe" list-cases | ConvertFrom-Json).cases
foreach ($case in "offscreen-clear","independent-graph") {
    $r = ($cases | Where-Object { $_.template.case -eq $case }).template
    $binding = if ($case -eq "offscreen-clear") { "none" } else { "VulkanMutableV1" }
    $source = if ($case -eq "offscreen-clear") { "src/rhi/tests/recipes/red-cyan.json" } else { "src/devtools/capture/recipes/quadrants-clear.json" }
    $r | Add-Member -NotePropertyName conditions -NotePropertyValue @{
        backend="vulkan"; adapter=$adapter; configuration="Release"; binding=$binding; fallback="none"
    }
    $r | ConvertTo-Json -Depth 12 | Set-Content -Encoding utf8NoBOM "$b/$case.json"
    python -B -I -S "$b/capture-replay-Release.pyz" "$b/$case.json" $source --output "$b/new-$case"
    if ($LASTEXITCODE) { throw "Replay failed for $case" }
}
ctest --test-dir $b -C Release -R '^origo-capture-replay-' --no-tests=error --output-on-failure
```

For D3D12 enable its backend and use `d3d12`, an explicit LUID and
`D3d12DirectV1` for the graph. Add `--strict-validation` for Vulkan sync
validation or a deployed D3D12 debug layer. An optional `--environment FILE`
is checked against the resolved plan. Use the bundle and relative file layout
from one trusted build. Its inventory pins the checker, reader, executable,
Composite shader and applicable SDK files by SHA-256. The runner checks the
actual device, build, binding and runtime from the child process. Only
deployed, registered cases can launch. Viewer cases use the offscreen host.

Use a new `--output` path outside prior runs and archives. The tool claims it
exclusively, copies the inputs, saves `check.json` and replaces a running
`replay.json` with the final `origo.replay-result/1` report. Exit 0 requires
the host and case checks to pass. Both readers verify each required package. On failure inspect `stage`,
`error`, the native log and any submitted prefix. A failure before host startup
has no Run. A failed device selection has a Run and no submissions. A failed
export can retain real submissions and partial files. Retry into a new directory.

The GPU test driver probes clear and independent graph support separately.
An unavailable case is listed as skipped. The driver returns 77 only when
no deployed case has a usable device. Automatic probes may pin a device with
a shared UUID by its unique LUID. Explicit selectors are passed through as
given and any failure to open the requested device fails the test.

- Clear records each graphics point before waiting. Its two completed readbacks
  must match the red and cyan pixel references. The package under `package/`
  keeps its import identity. The report relates it to the native Run through
  the source manifest and native log digests.
- The independent graph saves four packages under `exports/`. Pending and
  settled snapshots share the same primary and optional output identities.
  Only Quadrants has an output. Two primary submissions advance the recipe.
  The Composite submission has a separate point and imports the first color.

### Viewer replay

In the same build, enable `ORIGO_BUILD_VIEWER` and `ORIGO_BUILD_RENDER`.
The window is optional. Enable both `ORIGO_BUILD_PROFILING` and
`ORIGO_ENABLE_PROFILING` for the fixed measurement. Deploy the matching Scene
shaders with the Viewer. The runner checks the three Work programs and the six
base programs. Detailed additionally requires all four verification programs.
It accepts the device the Viewer actually opened only if the adapter, backend,
configuration, binding and runtime checks pass.

The following PowerShell 7 commands use a Develop build with both backends.
Select an explicit lowercase adapter from the listing. Each invocation needs
a new destination. Add `--strict-validation` for native diagnostics.

```powershell
$b = "build/windows-vs2026-x64"
cmake --build $b --config Develop --target origo-capture-replay
& "$b/Develop/origo-viewer.exe" --list-adapters --backend vulkan
$adapter = Read-Host "Adapter UUID or luid"
$cases = (& "$b/Develop/origo-capture.exe" list-cases | ConvertFrom-Json).cases
foreach ($case in "viewer-courtyard","viewer-measurement") {
    $entry = $cases | Where-Object { $_.template.case -eq $case }
    $r = $entry.template
    $r | Add-Member -NotePropertyName conditions -NotePropertyValue @{
        backend="vulkan"; adapter=$adapter; configuration="Develop"; binding="VulkanMutableV1"; fallback="none"
    }
    $r | ConvertTo-Json -Depth 12 | Set-Content -Encoding utf8NoBOM "$b/$case.json"
    $inputFile = "src/devtools/capture/recipes/" + $entry.inputName
    python -B -I -S "$b/capture-replay-Develop.pyz" "$b/$case.json" $inputFile --output "$b/new-$case"
    if ($LASTEXITCODE) { throw "Replay failed for $case" }
}
ctest --test-dir $b -C Develop -R '^origo-(viewer-offscreen-retry|capture-replay-viewer-.*)$' --no-tests=error --output-on-failure
```

- Courtyard applies the fixed shot once. Its initial and unchanged publications
  each own a scene and an output submission. A rejected attempt keeps the same
  logical step. A retry gets a fresh operation after cancellation settles.
  A rejected submit keeps its graph and submission attempt IDs with a zero
  point. A retryable descriptor shortage during recording carries
  `recordingFailure=out-of-descriptors`, a graph ID and no submission attempt.
  Neither failure adds an entry to `submissions`.
  Check `color.ppm`, the graph and Work events in `native.log` and the image
  digest in `replay.json`. Detailed also exports two verified packages, one
  per publication. Each retains its own import digest.
- Measurement records both warmup pairs and the 300 subsequent pairs. The
  host stops on a failed submission without replacing a member. On rejection,
  `decision` records the scene response and `settled` indicates whether the
  host confirmed cancellation, including during shutdown. The report maps
  each member to its operation, sequence, primary and output points. See
  `cutoff` for the recipe count and last sequence, and `progress.historyCutoff`
  for the frozen History position. `measurement/` contains the verified report
  and manifest. The native Run also owns the window.
- Use the [Viewer receipt checks](../../../apps/viewer/tests/README.md#offscreen-execution-receipts)
  for the controlled retry and negative cases. Strict validation and receipt
  collection change the workload. Keep these results separate from timing baselines.

## Compare runs offline

Build `origo-capture-compare` in the [CPU build](#build-and-test) or use the
copy built with `origo-capture-replay`. Keep `capture-compare.pyz` next to
the trusted `origo-capture` executable. The comparator uses the adjacent
recipe checker for replay inputs. It never launches a GPU host, executes
a command from the evidence or updates a baseline.

After the [Viewer example](#viewer-replay), run a second experiment and compare
the recorded publication roles. Each output directory must be new and outside
the inputs. Its parent must exist.

```powershell
$compare = "$b/Develop/capture-compare.pyz"
$left = "$b/new-viewer-courtyard"
$right = "$b/repeat-viewer-courtyard"
python -B -I -S "$b/capture-replay-Develop.pyz" "$b/viewer-courtyard.json" src/devtools/capture/recipes/reverse.json --output $right
if ($LASTEXITCODE) { throw "Replay failed" }
python -B -I -S $compare $left $right --output "$b/pair" --question alignment --question counts --question graph --question image
Get-Content -Raw "$b/pair/comparison.json" | ConvertFrom-Json -Depth 64 | Select-Object -ExpandProperty questions
ctest --test-dir $b -C Develop -R '^origo-capture-compare$' --no-tests=error --output-on-failure
```

Either operand may also be a relocated capture package. For example, to check
an old Detailed delivery against a specific publication of another Detailed
run, use `python -B -I -S $compare $oldPackage $newRun --publication initial --output "$b/view-pair"`.
Use `unchanged` for the repeated publication. This selection scopes the comparison
to counts and Work, or explicitly requested resources. It cannot recover the
old host's missing input history. Two standalone Detailed packages compare
their selected views directly.

For a standalone measurement package, the comparator orders members by numeric
Operation within that Run. It compares Work by the resulting one-based member
number. Missing evidence records both this number and the zero-based `index`
in the original `measurement.json` array.

The comparator records the digest of the root `replay.json` itself. Each file
referenced by a successful replay requires a SHA-256 digest of 64 lowercase
hexadecimal digits. A null, malformed or mismatched digest invalidates the
source before any image tolerance applies. A missing optional file with a
valid declared digest limits the questions that can be answered.

For a successful replay, `strictValidation` records the request. The comparator
checks the settings and validation summary against the native log or the
verified clear receipt. The `validation` condition reports the checked mode
(`sync`, `debug-layer` or `not-required`). A contradictory summary invalidates
the source. An absent clear package leaves the mode unknown.

`comparison.json` records the left reference, right candidate, recipe and
deployment conditions, raw file and manifest digests, Run and submission
locators, producer checks, comparison rules, thresholds and reproduction
arguments. Replace the output placeholder with a fresh path. Treat local paths
and driver details as potentially sensitive when sharing a report.

| Question | Scope |
| --- | --- |
| `alignment` | Registered inputs, actual path, effective observations and logical publication roles. The same native Run or a shared archive cannot demonstrate a new execution. |
| `counts` | Capacity, requested, effective, dropped and overflow from each delivery or frozen member. |
| `work` | Validate each ordered reservation and consumer locally. Compare multiplicities by fixed courtyard placement and section. Truncated prefixes may retain different members. Statistics alone cannot prove membership. |
| `graph` | Compare Viewer pass occurrences, commands, access and production relations. Show observation copies and barriers separately. Independent graph snapshots cover primary and optional output roles at both cutoffs. |
| `resources` | Compare matching 16-byte Work headers at the selected boundary or observed Detailed float4 positions with absolute tolerance 0.000002. An unbound execution snapshot cannot establish scene identity. |
| `image` | Full clear RGBA8 readbacks or the Viewer sRGB RGB8 composite. Each difference PPM repeats the largest absolute channel error in grayscale. The default limit is zero within a backend. Across backends supply `--max-channel-delta N` (0 to 255) to make a decision. |
| `performance` | Recompute frozen measurement coverage, exclusions and rank deltas (right minus left). A single pair lacks the cache controls and paired trials needed to establish an improvement. |

With no `--question`, the fixed case selects questions including Work for
courtyard and performance for measurement. A Statistics-only comparison may
therefore return 4 even when its counts and pixels match. Request individual
questions to narrow the claim. Inspect each result even on a nonzero exit.

| Exit | Meaning |
| --- | --- |
| 0 | Every requested question qualifies as equivalent, a legal reorder or a legal prefix |
| 1 | Invalid evidence or tool / output failure |
| 2 | Invalid invocation or unsafe destination |
| 3 | A difference or exceeded tolerance |
| 4 | Insufficient evidence |
| 5 | Incompatible inputs, identities or scopes |
| 6 | Unfinished or failed source execution |

## Measuring CPU costs

Enable both Capture options and testing. Build `origo-observation-costs`
in an optimized configuration. Run `origo-capture-pressure` through CTest for
the allocation boundary and repeated eviction checks. The executable prints
one JSON object per process. Use fresh processes with the
[paired comparison method](../../../apps/viewer/tests/README.md#capture-cost-comparisons).

```powershell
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

## External MCP adapter

Build `origo-capture-mcp` with Capture IO enabled. Its output is
`capture-mcp.pyz` in the build root. Only the stdio process needs the
[Python MCP SDK](https://github.com/modelcontextprotocol/python-sdk).
The Viewer, CLI and standalone reader keep their existing dependencies.

```powershell
cmake --build $io --config Release --target origo-capture-mcp origo-capture
python -m venv "$io/mcp-env"
$python = (Resolve-Path "$io/mcp-env/Scripts/python.exe").Path
& $python -I -m pip install "mcp==2.4.1"
$adapter = (Resolve-Path "$io/capture-mcp.pyz").Path
```

Use a dedicated environment with Python 3.11 or newer. Configure the MCP
client to launch `$python` with `-I`, `-B`, the absolute adapter filename and
the chosen options as separate arguments. For example, this PowerShell
snippet prepares the argument list for an online and offline handoff.

```powershell
$arguments = @("-I", "-B", $adapter, "--live",
    "--snapshot", (Resolve-Path $snapshot).Path,
    "--selection", (Resolve-Path $selection).Path,
    "--reports", (Resolve-Path $parent).Path)
```

Use the [saved Viewer reference](../../../apps/viewer/README.md#share-an-investigation-selection)
or a successful `--json shared` response for `$selection`. Set `$snapshot` to
its exported execution package and `$parent` to an existing return directory.
Use the Viewer working directory for direct navigation. The launcher grants
each capability explicitly. Tool arguments never select files or executables.

| Launch options | Tools and inputs |
| --- | --- |
| `--live` on Windows | `list_sessions()` verifies local registrations. Pass an exact `endpoint` to `shared_selection`. Call `show_submission` with that endpoint and the primary `operation` and `submission` as decimal strings. |
| `--snapshot DIR --selection FILE` | `open_snapshot()` verifies the fixed pair and returns the execution, selection, source and a process-local `handle`. This also works offline. |
| Add `--reports PARENT` to that pair | `write_report` takes the handle, `author`, `ruleVersion`, `finding`, `limits` and `nextExperiment`. It rechecks the selection and exact manifest, then [writes the report](#return-an-investigation-report) from those verified bytes. |

The adapter uses stdio only. It never requests new GPU work, freezes data,
exports files from the Viewer or changes a selection. Online reads follow the
Viewer measurement and revocation policy. A previously delivered file remains
available offline. Close the process to discard the handle. Start a new
process to grant different paths.

Results carry `origo.capture-mcp/1` and a `status` in structured content and
JSON text. Live summary IDs are decimal strings. A failed call sets
`isError`. Check `expired`, `restricted`, `denied`, `unavailable`, `stale`,
`verification-failed` or `conflict` before retrying. A shared reference can
still resolve with `coverage` set to `expired`. Only one operation runs at a
time. Overlapping requests can return `busy`. An input line over 64 KiB
closes the stream. If a write is interrupted, inspect the destination before
retrying. Existing report directories are never replaced.

## Return an investigation report

Use a verified execution snapshot and a [shared Viewer selection](../../../apps/viewer/README.md#share-an-investigation-selection).
Pass a saved `selection.json` or the UTF-8 JSON response from `live.py --json shared`.
Choose an existing output parent outside the package. For local navigation use
the Viewer working directory, or copy the complete report directory there.

```powershell
$reader = "$io/capture-reader.pyz"
$snapshot = Read-Host "Execution snapshot directory"
$selection = Read-Host "Selection file"
$parent = Read-Host "Return directory"
$result = python -I -B -S $reader $snapshot --selection $selection --write-report $parent `
    --author "Reviewer" --rule-version "producer/1" --finding "The output references the selected producer." `
    --limits "No pixel comparison." --next-experiment "Compare the same view in another run." | ConvertFrom-Json
if ($LASTEXITCODE) { throw "Could not write report" }
$report = Join-Path $parent $result.reportDirectory
python -I -B -S $reader $report --open-report --selection $selection
```

The writer creates `origo-report-<Run>-<revision>` only once. It copies the
verified execution and manifest bytes to `evidence/` and writes `report.json`
last. Keep all three files together. After relocation, `--open-report` works
offline without the original selection file. Supplying `--selection` also
requires an exact match with the expected revision, graph and section.

`origo.investigation/1` binds the `origo.selection/1` reference to the package ID,
profile, evidence ID, cutoff domain and value, and SHA-256 of the exact manifest.
The reader independently verifies the package and its association with the
reference. It never follows paths supplied by report fields. Each of the five
text fields must have content and fit in 1,024 UTF-8 bytes without ASCII control
characters. Reports are limited to 16 KiB. These checks establish consistency.
The author and interpretation remain claims by the report writer.

## Archive one frozen measurement

After the producer exits, use the **final** `.json` from a
[Viewer measurement](../../../apps/viewer/tests/README.md#measuring-a-fixed-set-of-submissions).
An unsuccessful measurement can still have a published report. Do not pass the
`.partial` file, console summary or event stream. To try the archived window instead:

```powershell
$tool = 'build/archive/Release/origo-capture.exe'
& $tool pack-measurement apps/viewer/tests/viewer-window-fifo-v3.json build/frozen
& $tool inspect build/frozen
python -I -B -S build/archive/capture-reader.pyz build/frozen
```

`pack-measurement` and `inspect` return 0 for a published or readable package, **not**
for measurement success. They check structure, identities, references and the manifest
projection. They do not recompute statistics. The Python reader runs the standalone
0031 `verify` rules on the archived report. Exit 0 and 3 both print verified JSON:
0 means measurement success, 3 a valid non-success. Exit 1 rejects invalid data;
2 indicates usage errors. `--strict-validation` is for clears only. A measurement
contains no native validation log; keep those logs separately.

The result includes the original stop, state counts, pending and missing members,
exclusions, five distributions with independent denominators and ranked operations,
the scene/Work intersection and zero-work exclusions. `complete` requires the target
count and no required gaps, counted once per member. `businessValid` means no excluded
members. Success requires both **and** a `complete` stop. A deadline still wins if all
results arrived. Window reports show recorded pacing and presentation conditions;
missing VSync requests remain unknown. Offscreen reports have no window conditions.

## Archive Viewer Detailed work

Build `origo-viewer` with the desired backends. It runs independently of Capture IO
and can be deployed separately. Run from the source root with a fresh export directory
and a different, fresh destination for each package.

```powershell
$viewer = 'build/gpu/Develop/origo-viewer.exe'
$tool = 'build/archive/Release/origo-capture.exe'
$reader = 'build/archive/capture-reader.pyz'
& $viewer --backend vulkan --courtyard-shot reverse --geometry-work detailed:8 `
    --capture-offscreen build/reverse.ppm --export-detailed build/deliveries
& $tool pack-detailed build/deliveries/1.json build/reverse-work
& $tool inspect build/reverse-work
python -I -B -S $reader build/reverse-work
```

Each delivered observation is a separate source. The initial shot and unchanged repeat
normally produce `1.json` and `2.json`. The producer matches the submitted receipt, view,
request and graphics queue before moving its diagnostic record into two bounded slots.
It writes the files after scene cleanup. Import only completed `.json` files.
`BudgetFull`, missing copies, mapping failures and wrong GPU sequences produce no
Detailed file for the affected submission. Preserve the Viewer log for those outcomes.
Statistics and unrequested observations cannot be upgraded by the export option.

The CLI checks identity and structure. The isolated Python reader checks the original
order against the fixed reference and the independently defined courtyard geometry,
material and first-triangle samples. A truncated list may end partway through the last
instance. An absent instance alone cannot establish a culling decision. Exit 0 confirms
the checks, 3 reports a producer rejection or content error with intact evidence, and
1 rejects unusable input. Native validation is checked separately during generation.

`origo-capture-detailed` covers CPU controls including reordered reservations and invalid
consumption. With Viewer enabled, `origo-capture-detailed-<backend>` runs the production
path. To repeat all three shots and six modes on a specific adapter, run:

```powershell
& $viewer --backend vulkan --list-adapters
$adapter = Read-Host 'Current adapter UUID or luid:<hex>'
python -B -I -S src/devtools/capture/tests/check_detailed_gpu.py `
    --viewer $viewer --tool $tool --reader $reader --backend vulkan --adapter $adapter `
    --matrix --strict-validation --output build/detailed-vulkan
```

Repeat for `d3d12` with its own adapter and output path. The matrix compares RGB with
direct rendering, checks dispatch and copy passes, verifies the original delivery
against the export, moves the package and runs both readers. Keep `results.json` and
the per-shot logs with the evidence. For fault injection use the
[Viewer tests](../../../apps/viewer/tests/README.md).

## Archive two clears

This example assumes a Release multi-config CPU build and an independently built RHI
test executable. Pick a fresh output directory for every invocation. Use the LUID
reported by the current boot or the Vulkan UUID where applicable.

```powershell
$exe = 'build/gpu/Develop/origo-rhi-readback-tests.exe'
$tool = 'build/archive/Release/origo-capture.exe'
$recipe = 'src/rhi/tests/recipes/red-cyan.json'
& $exe --backend vulkan --list-adapters
$adapter = Read-Host 'Adapter LUID with luid prefix or Vulkan UUID'
python -B src/rhi/tests/run_clear_recipe.py --exe $exe --backend vulkan --adapter $adapter --row-alignment 256 --strict-validation --output build/clear-source
& $tool pack-clear build/clear-source $recipe build/clear-package
& $tool inspect build/clear-package
python -I -B -S build/archive/capture-reader.pyz build/clear-package --strict-validation
```

Enter the selected `luid:<16 hex digits>` at the prompt.
Use `d3d12` for the other backend. Pass the original recipe file unmodified.
For the independent check copy just the package and the reader. The reader writes JSON
containing package and import identities, device, validation mode, cutoff, matches and
the first bad pixel if any. Exit 0 means both clears passed. Exit 1 rejects a package
or a required validation condition. Exit 2 indicates invalid arguments. Exit 3 preserves
a complete, correctly attributed report of bad pixels. The C++ tool reports publication
or inspection success separately from the pixel verdict. Use the Python reader to recheck
native diagnostics. Omit `--strict-validation` to allow an explicitly unchecked source.

## Wire contract

`origo.capture/1` uses `manifest.json` as its only entry. Each import receives a
fresh 128-bit package ID. The profile fixes the inventory and the cutoff domain.

### `execution-snapshot/1`

One `origo.execution/1` artifact in `execution.json` records a native Run, an
`evidence-position` cutoff, primary graph identity, optional publication, optional
output with the original producer and color, acquisition skip, presentation, timing
origins and Work. IDs and cursor positions are decimal strings. The embedded field
dictionary specifies nanoseconds and the four unsigned 32-bit Work key components.
A linked profile contains summary values, generation, publication or recovery
position and the source cutoff. No raw measurement samples or replay inputs are
implied. Different packages may describe the same operation at different cutoffs.

`first` and `limit` select the intersection with the original effective prefix.
The archive accepts up to 1,024 selected items and 256 KiB of snapshot metadata.
An available empty list is `[]`. Missing items are `null` with a separate payload
state. Pending Work has no counts. A successful standalone read verifies structure
and relationships even if some deliveries were pending at the cutoff. Use
`origo-capture inspect PACKAGE` for a summary or
`python -I -B -S capture-reader.pyz PACKAGE` for all selected fields.

### `execution-snapshot/2`

A selected [scene projection](include/origo/capture/SceneEvidence.h) switches
`StageSnapshot` to `origo.execution/2` in the same file. Executions without one
still use version 1. Both versions use the same size limits and publication path.

- Set `IndexBudget::sceneBytes` to cover one `sizeof(SceneEvidence)` per live slot.
  Zero disables this storage. With retention enabled, also budget one per Hold and
  one per version in `RetentionBudget::bytes`. Sharing a version uses only a reader
  credit. `Scene(id)` borrows the matching live or held projection until mutation.
- Supply the projection to `Append` with the original graph and publication.
  Attach `SceneResults` to the original Work settlement in `Update`. An incomplete
  Append pair fails as a unit. A Freeze copies the current scene values, including
  pending states. Reading a version never issues a copy or polls the producer.
- `scene-commands/1` records the Append and Finalize dispatches and the selected
  section draw when available. The keys identify the command, pass, program and
  variant. Draw, Append and Finalize occupy distinct passes in the primary graph.
  Command indices follow pass order. A recorded geometry producer must precede
  Draw. Finalize writes version 1 of a fresh bucket with no input producer.
  When commands are available, both dispatches remain required even if the
  readback budget was exhausted or the readback failed. Access indices are
  pass-local. View kinds 1, 2 and 3 denote raw SRV, structured SRV and structured
  UAV. Logical resource versions are graph-local.
- `work-header/1` records four 32-bit words at offset zero. `counts` selects the
  Finalize input, `bucket` its output and `append-counts` both sides of Append.
  Each sample carries the pass, resource and version at the selected boundary.
  Each passing instance requests at least one item. Zero passing instances
  must yield zero requests, even when only the bucket was sampled. Successful
  Work counts require zero invalid inputs. With frustum culling disabled every
  tested instance must pass. A failed delivery can still retain an independent
  raw header for diagnosis.
- `scene-section/1` records one published section, an optional accepted edit,
  the selected mapping upload if present, and an optional Detailed check. The
  scene ID scopes the slot and generation of each object. FP32 values use unsigned
  bit patterns with a column-major matrix. Upload counts follow the instance,
  geometry, material and mapping update order. Byte totals include all four tables.

Both readers check the selected relationships, including versions, capacities,
draw ranges, identities, indices and transformed position. The standalone reader
reports `sceneReview` for one snapshot. Use a checkpoint followed by consecutive
publications with one accepted override each on an otherwise static section to
check a history. For the [Viewer sample](../../../apps/viewer/tests/README.md#binding-inputs)
run the following from the export directory with an absolute path to the reader.

```powershell
python -I -S -B $reader late-3 --override-history late-4 late-5 late-6
```

Different publications in the history require distinct operations, graph IDs,
submissions and points within the Run. The primary graphics points must increase
but can have gaps. Multiple freezes of one submission describe one publication.
`overrideHistory.through` stops at the first gap. `verifiedConsumption` includes
each publication whose own inputs and delivered check agree, even after that gap.
The scene snapshot tests replay equal consumption from the preceding publication
without the clear edit. The chain must stop at the gap. A subsequent edit claiming
the old override as its predecessor passes individual package checks but fails
the consecutive history check.
A missing input blocks that comparison while independent headers remain readable.
Missing required files, damaged digests or contradictory values reject the package.
This profile cannot reconstruct a whole graph, a mesh or an arbitrary edit journal.

### Cross-process investigation checks

The [independent graph](../../app/tests/README.md#independent-graph-and-composition)
and [Viewer](../../../apps/viewer/tests/README.md#investigation-panel) recipes
reopen packages in a new directory with both readers. They also compare the
selected executions to the original host receipts. Keep the native log with each
sample to check what was submitted. The no-scene producer uses version 1 for
both cutoffs, including the operation without output. Its explicit RenderGraph
timing request is independent of the optional Profiler summary.

### `measurement-window/1`

One `window` evidence item (`measurement.window/1`) refers to `report`, the original
`origo.measurement/3` bytes in `measurement.json`. Only v3 is accepted here; use
the standalone `run_measurement.py --report` for v2 and final-dictionary v1 courtyard
reports. The native Run, dictionary generation, host, mode, anchor, target, actual
count, stop and `history-position` cutoff are checked against the report. This cutoff
is the history head at sealing, not the last operation, queue point or deadline.
Controlled fixtures can reuse a Run. Short IDs only have meaning in their own Run
and dictionary. A complete artifact is not evidence of complete coverage.

For `viewer-window`, both readers follow numeric operation order. Members with a
scene submission point must publish the same scene with strictly increasing
sequences after `startSequence`. With the `scene-submission` anchor, the first
publication must be `startSequence + warmed + 1` and each subsequent publication
must advance by one. Other window anchors allow gaps. Attempts without a scene
point do not advance the sequence.

The Viewer material map holds 25 entries for the courtyard and 4 for the raster
fixture. Both the explicit list capacity and a successful Work request count must
fit that map. A smaller list may truncate the request to its capacity. Automatic
capacity covers the entire map. Controlled measurements have their own plans.

`memberSetSha256` hashes the following sequence defined by this profile: sort by
unsigned numeric operation, reject duplicate operations, and append one ASCII line
per member with a final LF, no spaces and no header. Use the original canonical
decimal strings, including unsubmitted identities:

```text
run,dictionary,operation,step,sceneGraph.graph,sceneGraph.submission,outputGraph.graph,outputGraph.submission
```

An empty selection hashes zero bytes. Reordering the array changes the file digest
but not the set digest. Keep the original digest, keys, plan and cutoff independently
to detect replacement of an entire internally consistent package. The frozen report
contains Work observations, not raw Detailed arrays.

### `viewer-detailed/1`

One `geometry.detailed/1` item refers to the original `origo.viewer.detailed/1` bytes
in `detailed.json`. The import-scoped Run key hashes that file. The cutoff is its scene
sequence. Scene, revision, sequence, graphics point, color revision and output point
use decimal strings in the manifest. Retain the Viewer receipt and returned work as
distinct records. The data is in `work` for successful delivery or `work.evidence`
for a producer rejection with complete arrays. Retain the original failure diagnostic.

`fixed` contains all 25 courtyard map entries. `list` and `checks` each have exactly
`capacity` entries, including empty arrays at zero. The valid prefix has
`min(requestedCount, capacity)` elements. Positions are four components each.
A non-finite consumer component uses an object containing `fp32Bits` and fails content
verification. This format records public values only. It provides no raw shader layout,
reservation trace, screenshot or proof that different packages share an execution.

### `offscreen-clear/1`

The source schema has no native run identifier, so the receipt digest only identifies the imported
material within that package. Equal digests across packages do not establish common
execution. The second graphics point is the cutoff. Points, offsets, pitches and byte
counts use decimal strings. The original receipt retains its integer representation.

| Fixed file | Contents |
|---|---|
| `receipt.json` | Original schema 3 manual RHI manifest, including adapter, executable hash, loader settings and comparisons |
| `recipe.json` | Byte-exact [red/cyan v1](../../rhi/tests/recipes/red-cyan.json) pinned by both readers |
| `native.log` | Original backend log, including the device, driver, graphics points and rows |
| `red.npy`, `cyan.npy` | Runner's canonical NPY 1.0 header and 140 tight bytes each, C order, uint8 [5,7,4] |

The manifest fixes the inventory order, lengths, SHA-256 digests, encodings, target,
source, evidence IDs and full texture layout. Each graphics submission keeps its
original offset and row pitch separately from the 28-byte compact row. Both tools
check the actual row bytes against the log and recompute the comparisons. Padding
in the native report is synthetic and excluded. A complete second-frame failure
can be published. A missing frame, an unconfirmed identity or a running receipt
cannot. The reader skips optional top-level annotations. Required changes need a
new format or profile. Unknown versions fail closed.

## Publication and limits

Use an exclusively controlled parent on a filesystem supporting hard links.
`StagedPackage::StageClear`, `StageMeasurement` and `StageDetailed` claim a new directory and write
the immutable artifacts and `manifest.pending`.
Publication rereads the inputs and creates `manifest.json` in one no-replace link
operation, then removes the temporary name. Cancellation and failed writes can
leave an unpublished directory. Use a fresh destination on retry. This guarantees
a publication boundary for process interruption, without a power-loss durability
guarantee. Read completed, quiescent snapshots. Artifacts must be regular files with a
single link. The only permitted second link to `manifest.json` is `manifest.pending`
in the same directory, left after publication. Both names must identify the same file.
The readers never follow paths from reports, receipts or native diagnostics. The manifest,
pending manifest, Detailed delivery and clear JSON are limited to 256 KiB each. A measurement report,
native log or NPY is limited to 16 MiB each, by role, not extension. JSON permits
at most 32 nested containers and 1,000,000 values (including containers) per file,
no duplicate keys or non-finite numbers. A report can contain up to 4,096 members.
`snapshotBytes` accounts for frozen memory, not the encoded file or reader process.
Digests detect byte changes and do not authenticate the source. Review embedded
native paths before sharing logs.
