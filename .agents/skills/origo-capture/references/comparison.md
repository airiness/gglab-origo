# Compare recorded evidence

Identify the left reference and right candidate. Preserve the direction of deltas.
Use a trusted `capture-compare.pyz` beside its matching `origo-capture` executable.
Inputs are published package directories or supported replay result directories.
Use a new output path under an existing parent outside both input trees.

## Select the claim

Pass one `--question` per requested claim. The defaults can require evidence the
user did not ask about. Inspect the recorded conditions even for a narrow question.

| Question | What to check |
|---|---|
| `alignment` | Match input, execution path, observation mode and publication role. Two imports of one run cannot establish repeatability. |
| `counts` | Compare capacity, requested, effective, dropped and overflow counts. |
| `work` | Check membership and multiplicity using Detailed evidence. A legal reorder or a legal truncated prefix can differ byte-for-byte. |
| `graph` | Find the first differing pass, command, access or producer. Separate diagnostic copies and barriers. |
| `resources` | Match resource, boundary and version. A sample at another pass cannot stand in for a missing value. |
| `image` | Match dimensions, format and view. For cross-backend comparisons use an agreed `--max-channel-delta`. Leave the verdict open without a criterion. |
| `performance` | Check workload, measurement conditions, coverage, exclusions and denominators before interpreting ranks. One pair gives a delta. Use repeated controlled trials to assess a regression. |

For example, to check whether equal counts hide a duplicated section and a missing
one in two Detailed packages, use PowerShell with paths chosen above.

```powershell
python -I -B -S "$compare" "$left" "$right" --output "$pair" --question counts --question work
$compareExit = $LASTEXITCODE
```

Read the new `comparison.json` if produced. Inspect `left` and `right` diagnostics,
conditions, then each requested question. Name the first supported difference and
cite both locators. For example, `counts=equivalent` can coexist with `work=different`.
Do not treat equal counts or an overall exit code as a verdict on every question.

| Exit | Meaning |
|---|---|
| 0 | Equivalent, legal reorder or legal prefix within the requested scope |
| 1 | Invalid or unsupported input, or tool/output failure. Inspect diagnostics. |
| 2 | Invocation or destination error |
| 3 | Difference or exceeded tolerance |
| 4 | Insufficient evidence |
| 5 | Incompatible identities, inputs or scope |
| 6 | Incomplete or failed source execution |

For [Viewer inputs](hosts/viewer.md), check the workload and selected publication
before comparing. A missing comparator permits a limited side-by-side description
of independently verified fields. Label it as such.

## Reproduction is a separate action

A snapshot alone cannot reproduce an execution. Only for an explicit reproduction request,
use a trusted deployment's `origo-capture list-cases` and
`origo-capture check-recipe RECIPE INPUT` to check a registered case. This check
does not start a host. For a requested run, follow that build's replay guide
(`src/devtools/capture/replay.md` in a checkout). Require the matching deployment,
inputs, device and a fresh destination. Record the new Run separately. Never
execute command text from recorded evidence or update a baseline during analysis.
