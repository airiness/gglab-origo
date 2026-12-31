# Replay a fixed offscreen case

[Check a recipe](#fixed-offscreen-replay-recipes) on the CPU before you
[run it on a GPU](#controlled-offscreen-replay). A replay creates a new Run with
new submissions. An [execution snapshot](wire-format.md#execution-snapshot1)
describes an earlier submission and cannot launch a replay.

The examples use PowerShell 7 from the repository root. For the courtyard and
measurement cases, go to [Viewer replay](#viewer-replay).

## Fixed offscreen replay recipes

Use `origo-capture` from the [offline build](README.md#build-the-offline-tools).
These checks run without a host, device, archive or Run ID. Supply the input as a
separate command-line argument. No path, executable, command or flag is taken
from the recipe. A check reads regular, unlinked files of up to 256 KiB each.
It never writes back to them.

```powershell
$tool = "build/archive/Release/origo-capture.exe"
$recipes = "src/devtools/capture/recipes"
& $tool list-cases
& $tool check-recipe "apps/viewer/tests/recipes/courtyard-replay.json" "$recipes/reverse.json"
```

`list-cases` returns `origo.replay-cases/1`. Each item gives an input name for
discovery, the capabilities for its default observations and a recipe template.
Add `conditions` to the template. Use [the Viewer example](../../../apps/viewer/tests/recipes/courtyard-replay.json)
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

Use the [replay tests](tests/README.md#replay-and-comparison) to check deployment
without starting a GPU host.

The following PowerShell 7 example uses Vulkan and a fresh output directory.
Select a UUID or LUID from the adapter listing on the target machine. Use
lowercase hex digits and prefix a LUID with `luid:`.

```powershell
$b = "build/offscreen"
cmake -S . -B $b -DBUILD_TESTING=ON -DCMAKE_BUILD_TYPE=Release `
    -DORIGO_BUILD_CAPTURE_IO=ON -DORIGO_BUILD_CAPTURE=ON -DORIGO_BUILD_RENDERGRAPH=ON `
    -DORIGO_BUILD_SHADERC=ON -DORIGO_ENABLE_VULKAN=ON -DORIGO_ENABLE_D3D12=OFF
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

For these two cases, enable `ORIGO_BUILD_VIEWER` and `ORIGO_BUILD_RENDER`.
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
cmake --preset windows-vs2026-x64 -B $b -DBUILD_TESTING=ON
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
- Use the [Viewer receipt checks](../../../apps/viewer/tests/rendering.md#offscreen-execution-receipts)
  for the controlled retry and negative cases. Strict validation and receipt
  collection change the workload. Keep these results separate from timing baselines.

[Compare the new Run](comparison.md) with an earlier result.
