# Read a frozen package

Start with the published directory containing `manifest.json`. A lone artifact,
`manifest.pending` or a selection file cannot establish a published package.
Use the entire directory as supplied. For `report.json` use the
[report reader](reporting.md) instead.

## Verify offline

Use Python 3.8+ with the trusted reader. The example uses PowerShell variables
for the reader path and package directory. No running host, checkout, graphics
driver, network or MCP connection is needed.

```powershell
python -I -B -S "$reader" "$package"
$readerExit = $LASTEXITCODE
```

Keep stderr separate from the JSON on stdout. Decode identifiers losslessly.
`origo-capture inspect` alone checks structure and identity without all content
checks. A successful integrity check cannot authenticate the producer.

| Reader exit | Interpretation |
|---|---|
| 0 | Verified. Examine coverage and delivery states before claiming success for a particular operation. |
| 1 | Rejected package or failed required check. Report the diagnostic. Preserve original bytes. |
| 2 | Invocation error. Check the tool's help and the selected profile. |
| 3 | Verified adverse result. Read the JSON for the pixel mismatch, unsuccessful window or Detailed failure. |

## Follow one execution

For `execution-snapshot/1` and `execution-snapshot/2`, cite `packageId`, `profile`,
`cutoffDomain` and `cutoff`. Use the following checks relevant to the question.

1. Read `execution.primary.id` as a tuple of run, operation, graph, submission
   and completion point. Relate any publication by scene, revision and sequence.
   An independent graph can have a null publication.
2. Check `execution.output` separately. Match its producer to the primary identity
   and its color to the recorded source. Keep the output's own ID. Distinguish no
   output recorded at the cutoff, an acquisition skip, a submitted output and the
   recorded `presentation` result. A completion point alone cannot establish that a frame was displayed.
3. Read `execution.work.state` and `payload` first. Distinguish missing counts,
   `pending`, `budget-full`, `failed` and `not-selected` from a measured zero. For available
   counts distinguish requested from effective. `first` and `limit` select a slice
   of the effective list. Decode `items` using the package's dictionary. A null list
   supplies no items to inspect. An empty array is a known empty selection.
   Keep the original index (`first` plus offset) and generations. To name an
   object, require a mapping from that same scene publication.
4. Check timing selection, delivery, units and scope for each graph independently.
   A missing duration cannot be counted as zero. Scene evidence in v2 covers only
   the recorded commands, boundaries and section. Do not infer the entire graph.

For example, with 12 requested, 5 effective, `first=2` and two saved items, only
indices 2 and 3 are visible. You cannot identify the item at index 0 or conclude
that an absent object was culled. If presentation failed, report that separately
from Work coverage.

## Other profiles

- `measurement-window/1` records a sealed window. Check success, stop reason,
  coverage, exclusions and denominators. A sealed report can describe a partial run.
- `offscreen-clear/1` covers two readbacks. Inspect the device, validation mode
  and first mismatch. Add `--strict-validation` only for this profile when required.
  Offscreen pixels establish nothing about window presentation.
- `viewer-detailed/1` uses [Viewer-specific checks](hosts/viewer.md). Keep import
  identities distinct from native runs. An equal digest can reflect the same input.

When a matching host is still running, a Hold can receive later deliveries even
after eviction. A Freeze remains immutable. Report different cutoffs of the same
execution separately. Never substitute a live value into an earlier snapshot.
