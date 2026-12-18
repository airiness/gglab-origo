# Working on Origo

- Consult the relevant decision and acceptance criteria in the private Origo design documents. Use the notes for background and examples.
- Edit the root README only when explicitly requested or when a change would otherwise leave the project overview or getting-started instructions inaccurate.
- The host owns the main loop, device and presentation. Keep native GPU types inside their backend. Reuse GPU storage only after its last use completes on every queue that accessed it.
- Follow [CODING_STYLE.md](CODING_STYLE.md) for naming, layout and folders. For C++ changes, run `python tools/check_format.py` from the repository root.
- Create files in the source tree and list each one in its target in `CMakeLists.txt`; never add files through Visual Studio. Put public headers in the target's `FILE_SET HEADERS`, private headers next to its sources, and platform-only files inside the platform condition. Call `origo_source_tree()` after the last `target_sources()` of a new target.
- Use lasting semantic names for identifiers and filenames. Keep temporary implementation-stage numbers, commit labels and cache-epoch labels out of durable names and source comments. Explain behavior and constraints in comments; record implementation milestones and acceptance results in the Origo design documents.
- Before handoff, review the final diff against the design: verify module responsibilities and dependency direction, keep test-only logic out of production targets, and name or derive non-obvious constants.
- Preserve unrelated edits. Run the checks that exercise the changed behavior and report any relevant gaps.
- Use English for code, comments and commit messages. After each completed implementation, propose one short, imperative `type(scope): summary` commit subject in a plain fenced code block.
