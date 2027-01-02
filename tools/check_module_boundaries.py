"""Check literal includes for visibility and production dependency direction."""

import os
import posixpath
import re
import subprocess
import sys
from collections import defaultdict
from pathlib import Path


ROOT = Path(__file__).resolve().parents[1]
MODULES = tuple(Path(path) for path in (
    "src/devtools/capture",
    "src/app", "src/core", "src/devtools", "src/geometry", "src/math", "src/platform", "src/profiling",
    "src/render", "src/rendergraph", "src/rhi", "src/shader",
    "tools/shaderc",
    "apps/geometry-foundry", "apps/hub", "apps/viewer",
))
SHARED_TEST_ROOTS = (
    Path("src/render/tests/support/include/origo/render/test"),
    Path("src/rhi/tests/support/include/origo/rhi/test"),
    Path("src/rhi/tests/bindless/shaders"),
)
SOURCE_EXTENSIONS = {".c", ".cc", ".cpp", ".cxx", ".h", ".hh", ".hpp", ".hxx", ".inl",
                     ".slang", ".slangh"}
INCLUDE = re.compile(r'^[ \t]*#[ \t]*include(?:[ \t]|\\\n)*["<]([^">\n]+)[">]', re.MULTILINE)

# The writer shares an include directory with the optional CPU runtime. The directory
# alone is not a dependency boundary. New profiling headers default to runtime-only.
WRITER_HEADERS = {Path("src/profiling/include/origo/profiling") / name
                  for name in ("Context.h", "Definition.h")}
PRODUCTION_DEPENDENCIES = {
    "core": set(),
    "capture": {"core"},
    "math": {"core"},
    "geometry": {"math"},
    "viewer_shared": {"core", "geometry", "render"},
    "foundry_window": {"core", "math", "geometry", "foundry_simulation", "app_entry",
                       "app_window", "app_pacing", "window_submission", "app", "imgui",
                       "render", "rhi", "rendergraph", "platform", "foundry_archive"},
    "foundry_archive": {"core", "render", "rhi", "graph_capture", "capture"},
    "foundry_simulation": {"core", "math"},
    "foundry_offscreen": {"core", "geometry", "foundry_simulation", "app_entry", "render",
                          "rhi", "shader", "graph_capture", "capture", "foundry_archive"},
    "geometry-foundry": {"core", "math", "geometry", "foundry_simulation"},
    "platform": {"core"},
    "shader": {"core"},
    "profiling_api": {"core"},
    "profiling": {"core", "profiling_api"},
    "rhi": {"core", "platform", "shader"},
    "rendergraph": {"core", "rhi", "profiling_api"},
    "render": {"core", "math", "shader", "rhi", "rendergraph", "profiling_api"},
    "profile_inspection": {"core", "profiling", "profiling_api", "rendergraph", "rhi"},
    "app_pacing": set(),
    "imgui": {"imgui"},
    "imgui_input": {"platform", "imgui"},
    "app_window": {"platform", "rhi", "app_pacing"},
    "app_entry": {"core"},
    "window_submission": {"core", "rendergraph", "rhi"},
    "graph_profile": {"core", "profiling", "profiling_api", "rendergraph", "rhi"},
    "profile_projection": {"capture", "profiling"},
    "graph_capture": {"capture", "rendergraph", "rhi"},
    "measurement_report": {"core", "profiling", "profiling_api"},
    "devtools": {"core", "profiling", "profiling_api", "profile_inspection", "rendergraph",
                 "rhi", "shader", "imgui"},
}


def layer(module, path):
    if path in WRITER_HEADERS:
        return "profiling_api"
    if module.name == "viewer" and module / "shared" in path.parents:
        return "viewer_shared"
    if module.name == "devtools" and path.stem == "ImGuiInput":
        return "imgui"
    if module.name == "devtools" and path.stem == "ProfileInspection":
        return "profile_inspection"
    if module.name == "geometry-foundry" and (
            path.parent == module / "window" or path == module / "include/origo/geometry-foundry/Run.h"):
        return "foundry_window"
    if module.name == "geometry-foundry" and path in (module / "Archive.h", module / "Archive.cpp"):
        return "foundry_archive"
    if module.name == "geometry-foundry" and path.stem in {"World", "Replay"}:
        return "foundry_simulation"
    if module.name == "geometry-foundry" and path.parent == module and path.stem in {
            "Offscreen", "Output", "SceneAdapter", "Submission", "Win32Offscreen"}:
        return "foundry_offscreen"
    if module.name == "app":
        if path.stem in {"Run", "ExecutionRun"}:
            return "app_entry"
        if path.stem == "ImGuiInput":
            return "imgui_input"
        if path.stem == "FramePacer":
            return "app_pacing"
        if path.stem == "Window":
            return "app_window"
        if path.stem == "WindowSubmission":
            return "window_submission"
        if path.stem == "GraphProfile":
            return "graph_profile"
        if path.stem == "ProfileProjection":
            return "profile_projection"
        if path.stem == "GraphCapture":
            return "graph_capture"
        if path.stem == "MeasurementReport":
            return "measurement_report"
    return module.name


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
    platform_headers = set()
    public_names = {}
    private_names = defaultdict(list)
    for path, module in files.items():
        relative = path.relative_to(module)
        if module.name == "viewer" and relative.parts[0] == "shared":
            relative = relative.relative_to("shared")
        if module == Path("src/rhi") and relative.parts[:5] == ("win32", "include", "origo", "rhi", "win32"):
            platform_headers.add(path)
            relative = relative.relative_to("win32")
        if relative.parts[:3] == ("include", "origo", module.name):
            public_files.add(path)
            public_names[relative.relative_to("include").as_posix().casefold()] = path
        else:
            # A private file can be reached by a short spelling if someone adds its parent
            # or one of its ancestors to a foreign target's include directories.
            for index in range(len(path.parts)):
                private_names[Path(*path.parts[index:]).as_posix().casefold()].append(path)

    for source, module in files.items():
        text = (root / source).read_text(encoding="utf-8-sig")
        owner = layer(module, source)
        allowed = PRODUCTION_DEPENDENCIES.get(owner)
        if source in render and source in public_files:
            allowed = {"core", "math"}
        if owner == "rhi" and source in public_files:
            allowed = {"core"}
        if source in test_files:
            allowed = None
        for match in INCLUDE.finditer(text):
            name = match[1].replace("\\", "/")
            lookup_name = posixpath.normpath(name).casefold()
            if (allowed is not None and "imgui" not in allowed
                    and posixpath.basename(lookup_name) in {"imgui.h", "imgui_internal.h"}):
                line = text.count("\n", 0, match.start()) + 1
                yield f"{source.as_posix()}:{line}: forbidden dependency {owner} -> imgui"
                continue
            for directory in (source.parent, module, module / "include", Path(".")):
                resolved = (root / directory / name).resolve().as_posix().casefold()
                target = paths.get(resolved)
                if target:
                    candidates = (target,)
                    break
            else:
                public = public_names.get(lookup_name)
                candidates = (public,) if public else private_names.get(lookup_name, ())
            for target in candidates:
                if target in test_files and source not in test_files:
                    visibility = "test-only"
                elif target in platform_headers and source in public_files and source not in platform_headers:
                    visibility = "platform-specific"
                elif source in render and target in session:
                    visibility = "render-session"
                elif ((files[target] != module or source in public_files) and target not in public_files
                      and target not in shared_test_files):
                    visibility = "private"
                elif (target == Path("apps/geometry-foundry/include/origo/geometry-foundry/Run.h")
                      and module != files[target] and source != Path("apps/hub/Launch.cpp")):
                    visibility = f"forbidden dependency {owner} -> foundry_window"
                elif (allowed is not None and (dependency := layer(files[target], target)) != owner
                      and dependency not in allowed):
                    visibility = f"forbidden dependency {owner} -> {dependency}"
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
