# Compare runs offline

For Detailed or Viewer replay inputs, include [Viewer checks](README.md#viewer-checks) when building the comparator.

Select the questions your evidence can answer. For example, two runs with only
Statistics can establish whether counts agree. They cannot establish which items
were present. See [questions](#questions) and [exit codes](#exit-codes).

## Compare two results

Build `origo-capture-compare` in the [CPU build](README.md#build-the-offline-tools) or use the
copy built with `origo-capture-replay`. Keep `capture-compare.pyz` next to
the trusted `origo-capture` executable. The comparator uses the adjacent
recipe checker for replay inputs. It never launches a GPU host, executes
a command from the evidence or updates a baseline.

To compare two [Viewer Detailed packages](packages.md#archive-viewer-detailed-work),
run this example in PowerShell 7 from the repository root. Choose a new output
directory outside both inputs under an existing parent. Check `$verdict` and
each result in `comparison.json`.

```powershell
$compare = "build/archive/Release/capture-compare.pyz"
$left = Read-Host "Reference directory"
$right = Read-Host "Candidate directory"
$pair = Read-Host "New comparison directory"
python -B -I -S $compare $left $right --output $pair --question counts
$verdict = $LASTEXITCODE
if (Test-Path -LiteralPath "$pair/comparison.json") {
    $report = Get-Content -Raw "$pair/comparison.json" | ConvertFrom-Json -Depth 64
    $report.questions
    $report.left.diagnostic
    $report.right.diagnostic
}
```

Add `--question work` to check membership as well. If one section occurs twice
and another is missing, `counts` can be `equivalent` while `work` is `different`.

## Repeat a courtyard run

In the same session as the [Viewer example](replay.md#viewer-replay), run a second
experiment and compare the recorded publication roles. Use fresh destinations.

```powershell
$compare = "$b/Develop/capture-compare.pyz"
$left = "$b/new-viewer-courtyard"
$right = "$b/repeat-viewer-courtyard"
python -B -I -S "$b/capture-replay-Develop.pyz" "$b/viewer-courtyard.json" src/devtools/capture/recipes/reverse.json --output $right
if ($LASTEXITCODE) { throw "Replay failed" }
python -B -I -S $compare $left $right --output "$b/pair" --question alignment --question counts --question graph --question image
$verdict = $LASTEXITCODE
Get-Content -Raw "$b/pair/comparison.json" | ConvertFrom-Json -Depth 64 | Select-Object -ExpandProperty questions
```

## Inputs and evidence

Either operand may also be a relocated capture package. For example, to check
an old Detailed delivery against a specific publication of another Detailed
run, use `python -B -I -S $compare $oldPackage $newRun --publication initial --output "$b/view-pair"`.
Use `unchanged` for the repeated publication. This selection scopes the comparison
to counts and Work, or explicitly requested resources. It cannot recover the
old host's missing input history. Two standalone Detailed packages compare
their selected views directly.

For measurements, use the `courtyard-benchmark` workload from an
[offscreen measurement](replay.md#viewer-replay). The reader also verifies
`viewer-window` reports such as the [quick start sample](README.md#verify-a-measurement).
The comparator rejects those with `Unsupported measurement workload` (exit 1).

For a supported measurement package, the comparator orders members by numeric
operation within that Run. It compares Work by the resulting one-based member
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

## Questions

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

## Exit codes

| Exit | Meaning |
| --- | --- |
| 0 | Every requested question qualifies as equivalent, a legal reorder or a legal prefix |
| 1 | Invalid evidence or tool / output failure |
| 2 | Invalid invocation or unsafe destination |
| 3 | A difference or exceeded tolerance |
| 4 | Insufficient evidence |
| 5 | Incompatible inputs, identities or scopes |
| 6 | Unfinished or failed source execution |
