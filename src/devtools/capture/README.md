# Capture

Capture connects a graph submission to the results that arrive later. A host can
keep a short history, freeze one submission and export the evidence available at
that point. The offline tools can verify the package after the host exits.

| Task | Start here |
|---|---|
| Check a package someone sent me | [Read a package](#read-a-package) |
| Try Capture without a GPU | [Build the offline tools](#build-the-offline-tools) and [verify a measurement](#verify-a-measurement) |
| Integrate Capture into a host | [Track submissions and retain results](investigation.md) |
| Investigate a running Viewer | [Viewer controls and Windows client](../../../apps/viewer/live-capture.md) |
| Send findings back to the Viewer | [Return a report](investigation.md#return-an-investigation-report) or [configure the MCP adapter](mcp.md) |
| Reproduce or compare a result | [Replay a fixed case](replay.md) or [compare existing runs](comparison.md) |

## Read a package

With a published directory, a trusted `capture-reader.pyz` and Python 3.8 or newer,
run the following in PowerShell from the directory containing the reader.
The reader uses the standard library and needs no checkout, GPU, Viewer or network.

```powershell
$package = Read-Host "Directory containing manifest.json"
python -I -B -S ./capture-reader.pyz $package
```

Check the profile and cutoff before interpreting the result. A valid
[execution snapshot](wire-format.md#execution-snapshot1) can still have pending
deliveries. A [measurement](packages.md#archive-one-frozen-measurement) can be
complete enough to verify even if it stopped before reaching its target.

| Reader exit | Meaning |
|---|---|
| 0 | Verification succeeded. Check the recorded coverage for the question at hand. |
| 1 | The reader rejected the input or a required check failed. |
| 2 | Invalid command arguments. |
| 3 | Valid evidence records a pixel mismatch, unsuccessful measurement or Detailed content failure. |

The [comparator](comparison.md#exit-codes) has its own exit codes.

## Build options

The two libraries can be built independently. Both options default to `OFF`.
The Windows development presets enable Capture IO. Add `-DORIGO_BUILD_CAPTURE=ON`
to the configure command to include in-process investigation.

| Option | Target | Use |
|---|---|---|
| `ORIGO_BUILD_CAPTURE` | `origo::capture` | Correlate submissions, index history and [retain evidence](investigation.md#hold-and-freeze) in memory. |
| `ORIGO_BUILD_CAPTURE_IO` | `origo::capture_io` | Stage, publish and inspect [offline packages](packages.md) with [Package.h](include/origo/capture/Package.h). |

The host owns the device, submission, presentation and collection of results.
The runtime keeps CPU records. [Independent graphs](../../app/tests/README.md#independent-graphs)
can supply evidence without a scene. The Viewer can also record
[scene commands, selected resources and section data](wire-format.md#execution-snapshot2).
Enable both libraries to freeze and export a submission in the Viewer.

## Build the offline tools

From the repository root, use a fresh directory for this CPU-only build. The
PowerShell examples use Visual Studio and Release. A single-configuration
generator places `origo-capture` directly in the build directory.

```powershell
$io = "build/archive"
cmake -S . -B $io -DCMAKE_BUILD_TYPE=Release -DBUILD_TESTING=OFF `
    -DORIGO_BUILD_CAPTURE_IO=ON -DORIGO_ENABLE_VULKAN=OFF -DORIGO_ENABLE_D3D12=OFF
cmake --build $io --config Release --target origo-capture-compare
```

This target builds the `origo-capture` CLI and `capture-compare.pyz` together,
and places `capture-reader.pyz` at the build root. For just the CLI and reader,
build `origo-capture`. In the [full Visual Studio workspace](../../../apps/hub/tests/README.md#visual-studio-workspaces)
the tools are under **Tools**. The Viewer workspace omits the offline tools.

The build uses Python 3.8 or newer and the project's pinned nlohmann JSON library.
Capture IO uses Windows CNG or OpenSSL Crypto for SHA-256.

### Viewer checks

The generic reader validates Clear, measurement and execution snapshots without
any application sources. The comparator also handles generic captures. It cannot
verify a `viewer-detailed/1` delivery, attribute fixed placements or check a Viewer
replay without the trusted courtyard rules. Missing rules give an explicit error.

A build with Viewer supplies those rules. To include them in a CPU-only build,
add `"-DORIGO_CAPTURE_VIEWER_TESTS=$PWD/apps/viewer/tests"` to the configure command
above. To package just the reader with the same checks, run

```powershell
python -B -I -S tools/capture/build_reader.py viewer-reader.pyz --viewer-tests apps/viewer/tests
```

Add `--compare` or `--mcp` for the other bundles. Choose a trusted source directory
at build time. The deployed bundles never import checks from a capture.

## Verify a measurement

Use the checked-in measurement below to try the tools without launching a host.
Run this in the same PowerShell session. Choose a fresh output directory for
every import.

```powershell
$tool = "$io/Release/origo-capture.exe"
$reader = "$io/capture-reader.pyz"
$package = "$io/measurement-$(Get-Date -Format yyyyMMdd-HHmmss-fff)"
& $tool pack-measurement src/devtools/capture/tests/viewer-window-fifo-v3.json $package
if ($LASTEXITCODE) { throw "Could not publish the package" }
& $tool inspect $package
python -I -B -S $reader $package
```

`inspect` checks the package structure and identities. It prints `statistics=unverified`.
The Python reader recomputes the verdict. For this sample, look for `"success": true`
and `"stop": "complete"`. This sample exercises a Viewer window. To compare
measurements, use [offscreen courtyard runs](comparison.md#inputs-and-evidence).

## Reference and tests

- [Package examples](packages.md) cover frozen submissions, measurement reports,
  Viewer Detailed deliveries and RHI clears.
- [Wire format](wire-format.md) describes each profile's fields, publication rules
  and size limits.
- [Capture tests](tests/README.md) cover independent builds, archive verification,
  device checks and CPU costs. See [Running Origo checks](../../../TESTING.md)
  for test scopes and acceptance.
