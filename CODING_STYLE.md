# Origo coding style

## Names

| C++ element | Convention | Example |
|---|---|---|
| Module | Use the module's lowercase name in the namespace, public include path and CMake alias. | `origo::rhi`, `<origo/rhi/CommandList.h>` |
| Type, enum value, source file | Use PascalCase. Name a type's header and implementation after the type. | `CommandList.h`, `CommandList.cpp`, `WaitStatus::Timeout` |
| Function | Use a PascalCase verb that describes the operation. | `queue.Submit()`, `RequestCapture()` |
| Parameter, local, public data field | Use lowerCamelCase. Include units and the kind of index where relevant. | `result.frameSerial`, `rowPitchBytes`, `swapchainImageIndex` |
| Private data member | Prefix a PascalCase name with `m_`. | `m_Fence` |
| Named constant, project macro | Use `kPascalCase` for constants and `ORIGO_UPPER_SNAKE_CASE` for macros and CMake options. | `kDefaultFrameSlotCount`, `ORIGO_BUILD_TESTS` |

Use lasting domain names such as `TextureReadback`. A module namespace gives public types their context (`rhi::Device`). Keep the backend name where it distinguishes a concrete implementation (`VulkanDevice`). Spell acronyms as words in Origo identifiers (`GpuBuffer`, `TlasBuildInfo`, `sceneId`) and retain the spelling of native APIs.

Choose verbs that communicate the observable state. A successful `Submit` means the work entered the queue. GPU completion has its own query or wait result. Give serialized fields, algorithm IDs and named capture operations explicit spellings such as `schemaVersion`, `ray-query` and `CullInstances`. Recipes can then survive a C++ rename or a translated viewer label.

## Layout and file contents

- Use `typename` in every template type parameter declaration, including parameter packs. For example, `template <typename T, typename... Args>`.
- Use four spaces, Allman braces and one statement per line. Give every control body braces, even for a single statement. Short inline accessors may stay on one line. Attach pointers and references to the type (`Device*`, `const TextureDesc&`).
- Aim for 100 columns. Keep short uniform table records together when that helps readers compare fields. For an intentionally aligned table, a narrow pair of `// clang-format off` and `// clang-format on` markers can preserve its rows.
- Use UTF-8 without BOM and LF for authored source. End each nonempty source file with a newline. Git attributes define checkout exceptions, including CRLF for Windows batch files. Preserve literal bytes in raw strings and fixtures. Put byte-exact fixtures under `fixtures/byte-exact/` or mark their paths explicitly in [.gitattributes](.gitattributes).

## Folders and targets

Choose a file's folder by its role. Visual Studio filters mirror the folders under each target's root, so the folder is also where readers find the file. Don't define filters by hand.

| Folder | Contents |
|---|---|
| `src/<module>/include/origo/<module>/` | Public API of the module |
| `src/<module>/<backend>/` | Backend implementation and its private headers, such as `vulkan/` |
| `src/<module>/tests/`, `apps/<app>/tests/` | Tests of that module or application |
| `apps/<app>/` | Application sources |
| `apps/<app>/tools/` | Scripts that people run directly |
| `apps/<app>/recipes/` | Input data such as capture recipes |

Each target registers its root with `origo_source_tree()` in `CMakeLists.txt`. On Windows, configure fails when a C++ file under a registered root belongs to no target.

## Module boundaries

Share cross-module headers through `include/origo/<module>/` and list them in the owning
target's public `FILE_SET HEADERS`. Use the exported include directory when a target only
needs definitions from a header. Keep module-private include directories local to their
own module.

Run `python tools/check_module_boundaries.py` from the repository root. CI uses the same
check for literal includes between RHI, shader and shaderc, including tests in those modules.

## Platform code

Put platform-only code in its own files and select them in `CMakeLists.txt`. When a shared file must branch, test `#if ORIGO_PLATFORM(WINDOWS)` from `<origo/core/Platform.h>` instead of compiler-defined macros such as `_WIN32`. Give each supported platform its own branch. An `#else` means unsupported, never a particular other platform. Platform, compiler and graphics backend are separate choices; don't infer one from another. Include `<windows.h>` only in the source files that call Win32, with `WIN32_LEAN_AND_MEAN` and `NOMINMAX` defined just before it.

## Development checks

Use `ORIGO_DEV_ASSERT` for internal contracts such as thread ownership. Debug and Develop evaluate
the expression once and report a violation to stderr before terminating. Release skips the
expression. Keep required work outside assertions and guard any check-only state with
`#if ORIGO_DEVELOPMENT_BUILD`.

## Format check

From the repository root, run `python tools/check_format.py` (or `python3 tools/check_format.py`). People, agents and CI use the same read-only check. It needs Python 3.8+, Git and **clang-format 22** (any 22.x release; Visual Studio 2026 includes one). It looks on PATH and in Visual Studio's x64 LLVM installations on Windows, and reports the exact version it used. Set `ORIGO_CLANG_FORMAT` to an executable path to select it explicitly. A move to a new major version is its own change: update the check and reformat all sources in one commit.

The check validates [.clang-format](.clang-format) and checks tracked files and non-ignored new files marked `origo-format` in [.gitattributes](.gitattributes). It checks UTF-8 encoding, BOM and the final newline before running clang-format on each file. It reports the count and exits nonzero on a tool error or a formatting difference. Keep vendor code in `external/` or `third_party/` and generated code in `generated/`, or mark other such paths explicitly. Keep these paths and byte-exact fixtures out of editor format-on-save as well.

For corrections, use the pinned formatter in your editor on the changed lines, or run `clang-format -i path/to/NewFile.cpp` on a complete new file. Review the diff for naming, control braces and literal contents alongside the automatic check.

Format `.slang` and `.slangh` by hand with four spaces and Allman braces.
Keep each entry-point attribute on its own line. With the C++ style, clang-format
22 joins Slang attributes and compresses short shader bodies. Keep Slang files
out of the automatic C++ format check and editor format-on-save.
