# Investigate a submission

Use [Capture](README.md#build-options) to correlate a host's graph submissions and the results
that arrive later. For the Viewer controls and Windows client, see
[Investigate and share Viewer submissions](../../../apps/viewer/live-capture.md).
For an existing selection and snapshot, [return a report](#return-an-investigation-report).

## In-process submission evidence

Link the host to `origo::capture`. [Submission.h](include/origo/capture/Submission.h)
defines a value that links a primary graph to an optional output on the same graphics queue.
Hosts verify queue ownership with `origo::graph_capture` and forward the original
Work and timing deliveries. The value owns no GPU resources or history.
See the [independent graph](../../app/tests/README.md#independent-graph-and-composition)
and [Viewer checks](../../../apps/viewer/tests/capture.md#submission-evidence).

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

With Capture and Profiling enabled, the host uses `origo::profile_projection` to join the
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

See [execution snapshots](wire-format.md#execution-snapshot1) for the fields retained
at a cutoff and [snapshot tests](tests/README.md#frozen-executions) for relocation checks.

## Retain scene evidence

- Set `IndexBudget::sceneBytes` to cover one `sizeof(SceneEvidence)` per live slot.
  Zero disables this storage. With retention enabled, also budget one per Hold and
  one per version in `RetentionBudget::bytes`. Sharing a version uses only a reader
  credit. `Scene(id)` borrows the matching live or held projection until mutation.
- Supply the projection to `Append` with the original graph and publication.
  Attach `SceneResults` to the original Work settlement in `Update`. An incomplete
  Append pair fails as a unit. A Freeze copies the current scene values, including
  pending states. Reading a version never issues a copy or polls the producer.

See the [scene snapshot format](wire-format.md#execution-snapshot2) for the recorded fields.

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

See the [Viewer recipe](../../../apps/viewer/tests/capture.md#one-shot-work) for the
single graphics queue adapter and the controlled companion cases.

## Return an investigation report

Use a verified execution snapshot and a [shared Viewer selection](../../../apps/viewer/README.md#share-an-investigation-selection).
Pass a saved `selection.json` or the UTF-8 JSON response from `live.py --json shared`.
Choose an existing output parent outside the package. For local navigation use
the Viewer working directory, or copy the complete report directory there.

In PowerShell at the repository root, use the [offline tools build](README.md#build-the-offline-tools).
The selection alone identifies a submission. The exported snapshot supplies its evidence.

```powershell
$reader = "build/archive/capture-reader.pyz"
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
