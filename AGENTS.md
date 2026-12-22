# Working on Origo

- Consult the relevant decision and acceptance criteria in the private Origo design documents. Use the notes for background and examples.
- Edit the root README only when explicitly requested or when a change would otherwise leave the project overview or getting-started instructions inaccurate.
- Keep [TESTING.md](TESTING.md) as a high-level testing guide and routing index; put module-specific build and verification recipes in that module's README.
- The host owns the main loop, device and presentation. Keep native GPU types inside their backend. Reuse GPU storage only after its last use completes on every queue that accessed it.
- Follow [CODING_STYLE.md](CODING_STYLE.md) for naming, layout and folders. For C++ changes, run `python tools/check_format.py` from the repository root.
- Create files in the source tree and list each one in its target in `CMakeLists.txt`; never add files through Visual Studio. Put public headers in the target's `FILE_SET HEADERS`, private headers next to its sources, and platform-only files inside the platform condition. Call `origo_source_tree()` after the last `target_sources()` of a new target.
- Use lasting semantic names for identifiers and filenames. Keep temporary implementation-stage numbers, commit labels and cache-epoch labels out of durable names and source comments. Explain behavior and constraints in comments; record implementation milestones and acceptance results in the Origo design documents.
- Preserve unrelated edits. Follow [TESTING.md](TESTING.md) to run the checks that exercise the changed behavior and report any relevant gaps.
- Use English for code, comments and commit messages. After each completed implementation, propose one short, imperative `type(scope): summary` commit subject in a plain fenced code block.

## Design and review

Apply these checks during planning and before handoff. Review the diff, new files and build targets against the design. Fix issues introduced by the change and explain remaining exceptions.

- **Scope.** Reuse existing mechanisms. Justify new public APIs, dependencies and settings with current requirements. Avoid unrelated refactoring.
- **Module boundaries.** Keep app policy local and module internals private. When boundaries or dependencies change, check include and link direction and run `python tools/check_module_boundaries.py`.
- **Architecture.** Separate unrelated responsibilities. Make ownership and side effects explicit. Share abstractions only when consumers share a contract.
- **State and lifetime.** Distinguish request, submission, completion and presentation. Verify transitions and cleanup across success, partial completion, failure, retry, cancellation and shutdown.
- **Observability.** Keep execution decisions independent of diagnostics, profiling and capture. Verify behavior with instrumentation off and account for timing, synchronization and resource costs.
- **Test isolation.** Keep fixtures, fakes, fault injection and scripted scenarios in tests. Never add production APIs, branches or dependencies solely for tests. Exercise the production path, including relevant operation ordering.
- **Test effectiveness.** Use independent expectations and negative cases to check validators. When practical, confirm regression tests fail before the fix. Never weaken checks just to pass.
- **Magic numbers.** Name or derive non-obvious values in code and tests. Make units clear and explain policy choices.
