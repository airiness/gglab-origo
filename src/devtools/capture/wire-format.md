# Capture wire format

Use [Offline capture packages](packages.md) for commands and [Capture tests](tests/README.md)
for reader and publisher checks.

`origo.capture/1` uses `manifest.json` as its only entry. Each import receives a
fresh 128-bit package ID. The profile fixes the inventory and the cutoff domain.

| Profile | Cutoff |
|---|---|
| [`execution-snapshot/1`](#execution-snapshot1) and [`/2`](#execution-snapshot2) | Position in the evidence index at Freeze |
| [`measurement-window/1`](#measurement-window1) | History position when the window was sealed |
| [`viewer-detailed/1`](#viewer-detailed1) | Scene publication sequence |
| [`offscreen-clear/1`](#offscreen-clear1) | Second graphics completion point |

See [publication and limits](#publication-and-limits) for the shared file rules.

## `execution-snapshot/1`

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

## `execution-snapshot/2`

A selected [scene projection](include/origo/capture/SceneEvidence.h) switches
`StageSnapshot` to `origo.execution/2` in the same file. Executions without one
still use version 1. Both versions use the same size limits and publication path.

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
check a history. For the [Viewer sample](../../../apps/viewer/tests/rendering.md#binding-inputs)
run the following from the export directory with an absolute path to the reader.

```powershell
python -I -S -B $reader late-3 --override-history late-4 late-5 late-6
```

Different publications in the history require distinct operations, graph IDs,
submissions and points within the Run. The primary graphics points must increase
but can have gaps. Multiple freezes of one submission describe one publication.
`overrideHistory.through` stops at the first gap. `verifiedConsumption` includes
each publication whose own inputs and delivered check agree, even after that gap.

A missing input blocks that comparison while independent headers remain readable.
Missing required files, damaged digests or contradictory values reject the package.
This profile cannot reconstruct a whole graph, a mesh or an arbitrary edit journal.

## `measurement-window/1`

One `window` evidence item (`measurement.window/1`) refers to `report`, the original
`origo.measurement/3` bytes in `measurement.json`. Only v3 is accepted here. Use
the standalone `tools/capture/measurement.py --report` for v2 and final-dictionary v1 courtyard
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

To compute `memberSetSha256`, sort by unsigned numeric operation and reject duplicates.
Hash one ASCII line per member with a final LF, no spaces and no header. Fill the
fields in this order using the original canonical decimal strings, including
unsubmitted identities.

```text
run,dictionary,operation,step,sceneGraph.graph,sceneGraph.submission,outputGraph.graph,outputGraph.submission
```

An empty selection hashes zero bytes. Reordering the array changes the file digest
but not the set digest. Keep the original digest, keys, plan and cutoff independently
to detect replacement of an entire internally consistent package. The frozen report
contains Work observations, not raw Detailed arrays.

## `viewer-detailed/1`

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

## `offscreen-clear/1`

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
Each staging method on `StagedPackage` claims a new directory and writes the
immutable artifacts and `manifest.pending`.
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
