# Working on Origo

- Plan work around a usable feature. Check the behavior at risk as you work. Group broader regression, review and nonblocking fixes at feature completion. Follow [TESTING.md](TESTING.md) for stage acceptance and report gaps.
- Consult the relevant decision and acceptance criteria in the private Origo design documents. Use the notes for background and examples.
- Edit the root README only when explicitly requested or when a change would otherwise leave the project overview or getting-started instructions inaccurate.
- Keep [TESTING.md](TESTING.md) as a high-level testing guide and routing index; put module-specific build and verification recipes in that module's README.
- The host owns the main loop, device and presentation. Keep native GPU types inside their backend. Reuse GPU storage only after its last use completes on every queue that accessed it.
- Follow [CODING_STYLE.md](CODING_STYLE.md) for naming, layout and folders. For C++ changes, run `python tools/check_format.py` from the repository root before handoff.
- Create files in the source tree and list each one in its target in `CMakeLists.txt`; never add files through Visual Studio. Put public headers in the target's `FILE_SET HEADERS`, private headers next to its sources, and platform-only files inside the platform condition. Call `origo_source_tree()` after the last `target_sources()` of a new target.
- Use lasting semantic names for identifiers and filenames. Keep temporary implementation-stage numbers, commit labels and cache-epoch labels out of durable names and source comments. Explain behavior and constraints in comments; record implementation milestones and acceptance results in the Origo design documents.
- Preserve unrelated edits. Keep handoffs recoverable, including new files. Retain unresolved failures and irreplaceable originals. Routine checks need only a brief result unless the task requires more.
- Use English for code, comments and commit messages. After each completed implementation, propose one short, imperative `type(scope): summary` commit subject in a plain fenced code block.

## Build and verification storage

- Reuse the [CMake preset](CMakePresets.json) and `open-vs.bat` directories under `build/` for daily work, including the separate Viewer workspaces. Keep independent repositories and permanent backups outside `build/`. Reserve `.vs/` for Visual Studio.
- Isolate conflicting work, clean builds, fault experiments and acceptance builds. For isolated work, create one short, unique `build/tmp/<task>/` per task. Point CMake `-B` at a subdirectory per variant. Keep temporary scripts, logs and staged evidence alongside the variants. Use a fresh output directory for each run. Track the owner, purpose, status and last update in `run.json` at the task root.
- For acceptance, save each run separately under `../origo-history/<year>/<month>/<task>-<revision>/` outside the checkout. Preserve the [required evidence](TESTING.md#acceptance), local patches, commands, scripts and any exact binaries needed for replay or diagnosis. Omit regenerable intermediates and dependency caches.
- Read back the archive and verify its contents and SHA-256 hashes against the originals. Record the result, archive location and checksum in the private Origo `worklog/`. If archiving or verification fails, keep the originals and report the gap.
- Before handoff, clean up only the completed task's directory under `build/tmp/` once any required archive is verified. Check ownership, resolved paths and active use first. Never follow links, delete nested repositories or sweep `build/`. Preserve shared tools, pinned runs, unresolved failures and unrelated files.
- Report retained paths and reasons. Review interrupted runs after 24 hours and failed runs after 7 days. Age alone never authorizes deletion.

## Design and review

Apply these checks during planning and before handoff. Review the diff, new files and build targets against the design. Fix issues introduced by the change and explain remaining exceptions.

- **Scope.** Reuse existing mechanisms. Justify new public APIs, dependencies and settings with current requirements. Avoid unrelated refactoring.
- **Module boundaries.** Keep app policy local and module internals private. When boundaries or dependencies change, check include and link direction and run `python tools/check_module_boundaries.py`.
- **Architecture.** Separate unrelated responsibilities. Make ownership and side effects explicit. Share abstractions only when consumers share a contract.
- **State and lifetime.** Distinguish request, submission, completion and presentation. Verify transitions and cleanup across success, partial completion, failure, retry, cancellation and shutdown.
- **Observability.** Keep execution decisions independent of diagnostics, profiling and capture. Verify behavior with instrumentation off and account for timing, synchronization and resource costs.
- **Test isolation.** Keep fixtures, fakes, fault injection, scripted scenarios and expected results in test targets. Never add production APIs, branches, dependencies, shaders or runtime state solely for tests. Exercise the production path in its real operation order. Check that testing adds no work, allocations, readbacks or synchronization to normal startup or rendering. Justify any narrow private access by a fault that public behavior cannot expose. When touching existing probes, preserve supported diagnostics and consumers.
- **Test effectiveness.** Use independent expectations and negative cases to check validators. When practical, confirm regression tests fail before the fix. Never weaken checks just to pass.
- **Magic numbers.** Name or derive non-obvious values in code and tests. Make units clear and explain policy choices.
