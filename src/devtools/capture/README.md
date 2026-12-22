# Offline capture packages

Use `origo-capture` to archive an existing two-clear RHI run. Take the directory and
`capture-reader.pyz` to a machine with Python 3.8 or newer. The reader uses the standard
library and the bundled Vulkan, D3D12 and teardown diagnostic checks. It launches no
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
For Extended, enable the desired backends and Capture IO together in a test build. Build
`origo-rhi-readback-tests` in addition to the capture tests and use the same CTest filter.
Each enabled backend gets an `origo-capture-clear-<backend>` test. A missing automatically
selected adapter can skip that test. For explicit per-device acceptance, supply
`--adapter` and `--strict-validation` to [check_clear.py](tests/check_clear.py)
with `--backend`, `--exe` (RHI readback), `--tool` (origo-capture) and `--reader`
(capture-reader.pyz). See [RHI validation](../../rhi/tests/README.md#validation-evidence)
for native layer prerequisites.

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

`origo.capture/1` currently supports `offscreen-clear/1`. The sole entry is
`manifest.json`. A fresh 128-bit package identifier scopes the import. The source
schema has no native run identifier, so the receipt digest only identifies the imported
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

Use an exclusively controlled parent on a filesystem supporting hard links. Staging
claims a new directory and writes five immutable inputs and `manifest.pending`.
Publication rereads the inputs and creates `manifest.json` in one no-replace link
operation, then removes the temporary name. Cancellation and failed writes can
leave an unpublished directory. Use a fresh destination on retry. This guarantees
a publication boundary for process interruption, without a power-loss durability
guarantee. Read completed, quiescent snapshots. Inventory names are fixed regular
files, no path in a receipt or native diagnostic is followed. JSON is limited to
256 KiB per file and other inputs to 16 MiB each. Digests detect byte changes and
do not authenticate the source. Review embedded native paths before sharing logs.
