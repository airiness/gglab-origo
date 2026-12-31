# Offline capture packages

[Build the offline tools](README.md#build-the-offline-tools) and run these PowerShell
examples from the repository root. Adjust the GPU build paths to match the producer.
Choose a new destination for each import. Use a parent directory you control on a
filesystem that supports hard links.

| Input | Publisher | What the independent reader checks |
|---|---|---|
| [Frozen submission](#publish-a-frozen-submission) | `StageSnapshot` | Submission identities and evidence available at the selected cutoff |
| [Final measurement report](#archive-one-frozen-measurement) | `pack-measurement` | Window membership, coverage, ranks and stop reason |
| [Viewer Detailed delivery](#archive-viewer-detailed-work) | `pack-detailed` | Work reservations and consumption against the reference scene |
| [RHI clear record](#archive-two-clears) | `pack-clear` | Source log, texture layout and pixel values |

Copy the complete published directory and `capture-reader.pyz` to read it elsewhere.
See [wire format](wire-format.md) for the inventory, [publication and limits](wire-format.md#publication-and-limits)
for interrupted writes, and [Capture tests](tests/README.md) for negative cases.

## Publish a frozen submission

A host can [freeze and stage a submission](investigation.md#hold-and-freeze) with
[Package.h](include/origo/capture/Package.h). In the Viewer, use
[Export frozen](../../../apps/viewer/live-capture.md#start-a-local-investigation).
Check the package even if you have no running host.

```powershell
$snapshot = Read-Host "Execution snapshot directory"
& "build/archive/Release/origo-capture.exe" inspect $snapshot
python -I -B -S build/archive/capture-reader.pyz $snapshot
```

A valid snapshot can include pending results. Freezing again after delivery creates
another version. To return findings against a particular selection, use the
[report workflow](investigation.md#return-an-investigation-report).

## Archive one frozen measurement

After the producer exits, use the **final** `.json` from a
[Viewer measurement](../../../apps/viewer/tests/profiling.md#measuring-a-fixed-set-of-submissions).
An unsuccessful measurement can still have a published report. Do not pass the
`.partial` file, console summary or event stream.

Try the checked-in sample with the [quick start](README.md#verify-a-measurement).
To archive your own report, replace the sample path with the final JSON file.

`pack-measurement` and `inspect` check structure, identities, references and the
manifest projection. The Python reader also recomputes the statistics. It prints
verified JSON for successful measurements (exit 0) and unsuccessful ones (exit 3).
Keep native validation logs separately. Only clears support `--strict-validation`.

The result includes the original stop, state counts, pending and missing members,
exclusions, five distributions with independent denominators and ranked operations,
the scene/Work intersection and zero-work exclusions. `complete` requires the target
count and no required gaps, counted once per member. `businessValid` means no excluded
members. Success requires both **and** a `complete` stop. A deadline still wins if all
results arrived. Window reports show recorded pacing and presentation conditions.
Missing VSync requests remain unknown. Offscreen reports have no window conditions.

## Archive Viewer Detailed work

Use a reader built with [Viewer checks](README.md#viewer-checks).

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

To check every shot and mode, run the [Detailed GPU matrix](tests/README.md#viewer-detailed-work).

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

Prefix a 16-digit hexadecimal LUID with `luid:`.
Use `d3d12` for the other backend. Pass the original recipe file unmodified.
For the independent check copy just the package and the reader. The reader writes JSON
containing package and import identities, device, validation mode, cutoff, matches and
the first bad pixel if any. Exit 0 means both clears passed. Exit 1 rejects a package
or a required validation condition. Exit 2 indicates invalid arguments. Exit 3 preserves
a complete, correctly attributed report of bad pixels. The C++ tool reports publication
or inspection success separately from the pixel verdict. Use the Python reader to recheck
native diagnostics. Omit `--strict-validation` to allow an explicitly unchecked source.
