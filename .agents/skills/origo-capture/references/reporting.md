# Return or reopen an investigation

Answer in chat unless a portable report is requested. Record the finding, its
supporting fields, the evidence limit and one discriminating next experiment.
When a report is requested, use a verified execution snapshot with a publication
and its actual `origo.selection/1` reference or successful `--json shared` reply.
A scene-free graph can still be investigated without a shareable selection.

## Match the target

Keep the original selection revision, primary identity, publication, output,
graph focus and optional section. A selection revision is distinct from the scene
revision. Reject a mismatch. Never synthesize a selection, substitute the latest
execution or edit a reference to fit. A live summary alone cannot back a report.

## Publish with the authorized tool

- **MCP.** Call `open_snapshot` for the configured pair. Verify the returned
  selection and source against the task. If `write_report` is available and
  requested, pass the current process-local `handle` and the five fields below.
  A stale handle requires rechecking the target. A handle from a previous
  connection is invalid.
- **CLI.** Use the [trusted reader](investigation.md) with an existing, authorized
  return parent outside the evidence. The reader validates the pair at write time.
  `--selection` alone is not a read-only check for a bare snapshot.

Supply `author`, `ruleVersion` (the actual criterion used), `finding`, `limits` and
`nextExperiment`. Each must be nonempty, at most 1,024 UTF-8 bytes, with no ASCII
control characters. The whole report has a 16 KiB limit. Use PowerShell variables
for paths and the five investigation-specific values.

```powershell
python -I -B -S "$reader" "$snapshot" --selection "$selection" --write-report "$parent" `
    --author "$author" --rule-version "$ruleVersion" --finding "$finding" `
    --limits "$limits" --next-experiment "$nextExperiment"
```

Check for exit 0 or MCP status `ok`. On success, use the returned
`reportDirectory` under the chosen parent. Preserve
`report.json` together with `evidence/manifest.json` and `evidence/execution.json`.
If a write is interrupted, inspect the destination before any retry. Do not
replace an existing report. For direct navigation in Viewer use its authorized
working directory as the return parent. The user chooses **Open report**.

## Reopen independently

Set `$reportDir` to the directory containing `report.json`. Include the expected
selection when available. Omit `--selection` and its argument for a standalone
report after relocation.

```powershell
python -I -B -S "$reader" "$reportDir" --open-report --selection "$selection"
```

Check the returned selection, package ID, manifest digest and cutoff. A valid
binding establishes consistency of the evidence. Evaluate the author's claims
independently. If the tool or permissions prevent reopening, state that gap.
