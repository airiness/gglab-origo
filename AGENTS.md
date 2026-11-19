# Working on Origo

- Consult the relevant decision and acceptance criteria in the [Origo design documents](https://github.com/airiness/gglab-origo-docs). Use the notes for background and examples.
- The host owns the main loop, device and presentation. Keep native GPU types inside their backend. Reuse GPU storage only after its last use completes on every queue that accessed it.
- Follow [CODING_STYLE.md](CODING_STYLE.md) for naming and layout. For C++ changes, run `python tools/check_format.py` from the repository root.
- Preserve unrelated edits. Run the checks that exercise the changed behavior and report any relevant gaps.
- Use English for code, comments and commit messages. After each completed implementation, propose one short, imperative `type(scope): summary` commit subject in a plain fenced code block.
