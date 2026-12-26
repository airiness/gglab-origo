# Origo coding style

## Names

| C++ element | Convention | Example |
|---|---|---|
| Module | lowercase | `origo::rhi` |
| Type, enum value, source file | PascalCase | `CommandList.h`, `WaitStatus::Timeout` |
| Function | PascalCase verb | `queue.Submit()`, `RequestCapture()` |
| Parameter, local, public data field | lowerCamelCase | `result.frameSerial` |
| Private data member | `m_` followed by PascalCase | `m_Fence` |
| Named constant | `kPascalCase` | `kDefaultFrameSlotCount` |
| Project macro, CMake option | `ORIGO_UPPER_SNAKE_CASE` | `ORIGO_BUILD_VIEWER` |

Use the module's lowercase name in the namespace, public include path and CMake alias.
For example, the `rhi` module provides `<origo/rhi/CommandList.h>`. Name a type's header and
implementation after the type, as in `CommandList.h` and `CommandList.cpp`. Include units and the
kind of index where relevant, as in `rowPitchBytes` and `swapchainImageIndex`.

Use lasting domain names such as `TextureReadback`. A module namespace gives public types their
context (`rhi::Device`). Keep the backend name where it distinguishes a concrete implementation
(`VulkanDevice`). Spell acronyms as words in Origo identifiers (`GpuBuffer`, `TlasBuildInfo`,
`sceneId`) and retain the spelling of native APIs.

Choose verbs that describe the operation and communicate the observable state. A successful `Submit`
means the work entered the queue. GPU completion has its own query or wait result. Give serialized
fields, algorithm IDs and named capture operations explicit spellings such as `schemaVersion`,
`ray-query` and `CullInstances`. Recipes can then survive a C++ rename or a translated viewer label.

## Layout and file contents

- Use `typename` in every template type parameter declaration, including parameter packs.
  For example, `template <typename T, typename... Args>`.
- Use four spaces, Allman braces and one statement per line. Give every control body braces, even
  for a single statement. Short inline accessors may stay on one line. Attach pointers and
  references to the type (`Device*`, `const TextureDesc&`).
- Aim for 100 columns. Keep short uniform table records together when that helps readers compare
  fields. For an intentionally aligned table, a narrow pair of `// clang-format off` and
  `// clang-format on` markers can preserve its rows.
- Use UTF-8 without BOM and LF for authored source. End each nonempty source file with a newline.
  Git attributes define checkout exceptions, including CRLF for Windows batch files. Preserve
  literal bytes in raw strings and fixtures. Put byte-exact fixtures under `fixtures/byte-exact/`
  or mark their paths explicitly in [.gitattributes](.gitattributes).

## Folders and targets

Choose a file's folder by its role. Visual Studio filters mirror the folders under each target's
root, so the folder is also where readers find the file. Don't define filters by hand.

| Folder | Contents |
|---|---|
| `src/<module>/include/origo/<module>/` | Public API of the module |
| `src/<module>/<backend>/` | Backend implementation and its private headers, such as `vulkan/` |
| `src/<module>/tests/`, `apps/<app>/tests/` | Tests of that module or application |
| `apps/<app>/` | Application sources |
| `apps/<app>/tools/` | Scripts that people run directly |
| `apps/<app>/recipes/` | Input data such as capture recipes |

Each target registers its root with `origo_source_tree()` in `CMakeLists.txt`. On Windows, configure
fails when a C++ file under a registered root belongs to no target.

## Module boundaries

Share cross-module headers through `include/origo/<module>/` and list them in the owning
target's public `FILE_SET HEADERS`. Use the exported include directory when a target only
needs definitions from a header. Keep module-private include directories local to their
own module.

Run `python tools/check_module_boundaries.py` from the repository root. CI checks literal
includes for private and test-only headers and for dependency direction, including modules
omitted by the local build. Top-level CMake configuration checks direct and interface links
in `cmake/ModuleBoundaries.cmake`. With testing enabled, build `all_verify_interface_header_sets`
to compile the profiling and inspection headers with their consumers' dependencies.

## Platform code

Put platform-only code in its own files and select them in `CMakeLists.txt`. When a shared file
must branch, test `#if ORIGO_PLATFORM(WINDOWS)` from `<origo/core/Platform.h>` instead of
compiler-defined macros such as `_WIN32`. Give each supported platform its own branch. An `#else`
means unsupported, never a particular other platform. Platform, compiler and graphics backend
are separate choices. Don't infer one from another. Include `<windows.h>` only in the source files
that call Win32, with `WIN32_LEAN_AND_MEAN` and `NOMINMAX` defined just before it.

## Development checks

Use `ORIGO_DEV_ASSERT` for internal contracts such as thread ownership. Debug and Develop evaluate
the expression once and report a violation to stderr before terminating. Release skips the
expression. Keep required work outside assertions and guard any check-only state with
`#if ORIGO_DEVELOPMENT_BUILD`.

## Format check

From the repository root, run `python tools/check_format.py` (or `python3 tools/check_format.py`).
Local checks and CI use the same read-only script. It needs Python 3.8+, Git, **clang-format 22**
and the **Slang release pinned in [cmake/Slang.cmake](cmake/Slang.cmake)** for `slangd`.

- The script looks for clang-format on PATH and in Visual Studio's x64 LLVM installations on
  Windows. Use `ORIGO_CLANG_FORMAT` to select a specific executable. A clang-format major upgrade
  should update the check and reformat all sources in one commit.
- The script looks for `slangd` on PATH and in CMake's Slang packages under `build/`. Use
  `ORIGO_SLANGD` to select another copy of the pinned release. Keep the release's `slangc`
  executable beside `slangd` so the script can verify the package version. When updating the CMake
  pin, update the Slang release and archive checksum in the
  [format workflow](.github/workflows/source-and-tooling.yml).

The check validates [.clang-format](.clang-format) and selects tracked and non-ignored new files
marked `origo-format` in [.gitattributes](.gitattributes). It checks UTF-8 encoding, BOM and the
final newline, then uses clang-format for C++ and `slangd` document formatting for `.slang` and
`.slangh`. It reports the versions and file counts and exits nonzero on a tool error or formatting
difference. Keep vendor code, generated files and byte-exact fixtures outside the check and editor
format-on-save.

For C++, format changed lines in your editor or use `clang-format -i path/to/NewFile.cpp` for a
complete new file. For Slang, use the editor's full-document format command with the Slang language
server and the repository's `.clang-format`. Keep each entry-point attribute on its own line.
Review the diff for naming, control braces and literal contents alongside the automatic check.
