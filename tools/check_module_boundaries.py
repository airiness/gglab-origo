"""Check private headers and test-only headers across Origo modules and apps."""

import os
import posixpath
import re
import subprocess
import sys
from collections import defaultdict
from pathlib import Path


ROOT = Path(__file__).resolve().parents[1]
MODULES = tuple(Path(path) for path in (
    "src/app", "src/devtools", "src/platform", "src/profiling", "src/render", "src/rendergraph", "src/rhi", "src/shader",
    "tools/shaderc",
    "apps/hub", "apps/sandbox", "apps/shader-sample", "apps/viewer",
))
SHARED_TEST_ROOTS = (
    Path("src/render/tests/support/include/origo/render/test"),
    Path("src/rhi/tests/support/include/origo/rhi/test"),
    Path("src/rhi/tests/bindless/shaders"),
)
SOURCE_EXTENSIONS = {".c", ".cc", ".cpp", ".cxx", ".h", ".hh", ".hpp", ".hxx", ".inl",
                     ".slang", ".slangh"}
INCLUDE = re.compile(r'^[ \t]*#[ \t]*include(?:[ \t]|\\\n)*["<]([^">\n]+)[">]', re.MULTILINE)


def module_files(root):
    output = subprocess.check_output(
        ["git", "ls-files", "--cached", "--others", "--exclude-standard", "--deduplicate", "-z",
         "--", *(module.as_posix() for module in MODULES)],
        cwd=root,
    )
    files = {}
    for name in filter(None, output.split(b"\0")):
        path = Path(os.fsdecode(name))
        source = root / path
        if path.suffix.lower() not in SOURCE_EXTENSIONS or source.is_symlink() or not source.is_file():
            continue
        module = next(module for module in MODULES if module in path.parents)
        files[path] = module
    return files


def render_sources(root, target):
    """Read literal source lists for Render's two targets, including optional builds."""
    module = Path("src/render")
    manifest = root / module / "CMakeLists.txt"
    if not manifest.is_file():
        return set()
    text = re.sub(r"#[^\n]*", "", manifest.read_text(encoding="utf-8-sig"))
    lists = re.findall(rf"\b(?:add_library|target_sources)\(\s*{target}\s+([^)]*)\)", text)
    return {module / name for group in lists for word in group.split()
            if Path(name := word.strip('"')).suffix in SOURCE_EXTENSIONS}


def check_includes(root, files):
    render = render_sources(root, "origo_render")
    session = render_sources(root, "origo_render_session")
    # Windows accepts case-insensitive spellings even though CI runs on Linux.
    paths = {(root / path).resolve().as_posix().casefold(): path for path in files}
    test_files = {path for path, module in files.items()
                  if path.relative_to(module).parts[0] == "tests"}
    shared_test_files = {path for path in test_files
                         if any(directory in path.parents for directory in SHARED_TEST_ROOTS)}
    public_files = set()
    public_names = set()
    private_names = defaultdict(list)
    for path, module in files.items():
        relative = path.relative_to(module)
        if relative.parts[:3] == ("include", "origo", module.name):
            public_files.add(path)
            public_names.add(relative.relative_to("include").as_posix().casefold())
        else:
            # A private file can be reached by a short spelling if someone adds its parent
            # or one of its ancestors to a foreign target's include directories.
            for index in range(len(path.parts)):
                private_names[Path(*path.parts[index:]).as_posix().casefold()].append(path)

    for source, module in files.items():
        text = (root / source).read_text(encoding="utf-8-sig")
        for match in INCLUDE.finditer(text):
            name = match[1].replace("\\", "/")
            lookup_name = posixpath.normpath(name).casefold()
            for directory in (source.parent, module, module / "include"):
                resolved = (root / directory / name).resolve().as_posix().casefold()
                target = paths.get(resolved)
                if target:
                    candidates = (target,)
                    break
            else:
                if lookup_name in public_names:
                    continue
                candidates = private_names.get(lookup_name, ())
            for target in candidates:
                if target in test_files and source not in test_files:
                    visibility = "test-only"
                elif source in render and target in session:
                    visibility = "render-session"
                elif (files[target] != module and target not in public_files
                      and target not in shared_test_files):
                    visibility = "private"
                else:
                    continue
                line = text.count("\n", 0, match.start()) + 1
                yield (f"{source.as_posix()}:{line}: include '{match[1]}' reaches "
                       f"{visibility} file {target.as_posix()} in {files[target].as_posix()}")


def main(root=ROOT):
    files = module_files(root)
    violations = list(check_includes(root, files))
    for violation in violations:
        print(violation, file=sys.stderr)
    print(f"Module boundaries: checked {len(files)} files, {len(violations)} violations.")
    return 1 if violations else 0


if __name__ == "__main__":
    try:
        sys.exit(main())
    except (OSError, ValueError, subprocess.CalledProcessError) as error:
        print(f"Module boundary check failed: {error}", file=sys.stderr)
        sys.exit(1)
