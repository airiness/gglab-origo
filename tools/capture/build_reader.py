"""Bundle the independent reader with native diagnostics and frozen report verification."""

import argparse
from pathlib import Path
import zipfile


def build(destination, mode=None, viewer_tests=None):
    here = Path(__file__).resolve().parent
    viewer_files = []
    if viewer_tests:
        viewer_files.append("courtyard_reference.py")
        if mode == "--compare":
            viewer_files.extend(("viewer_receipts.py", "viewer_test_support.py", "run_courtyard_capture.py"))
        for name in viewer_files:
            if not (viewer_tests / name).is_file():
                raise SystemExit(f"Missing Viewer check: {viewer_tests / name}")
    with zipfile.ZipFile(destination, "w") as archive:
        if mode == "--mcp":
            archive.write(here / "mcp_adapter.py", "__main__.py")
            for name in ("verify_package.py", "live.py", "mcp_tools.py"):
                archive.write(here / name, name)
        elif mode == "--compare":
            archive.write(here / "compare.py", "__main__.py")
            for name in ("verify_package.py", "comparison_sources.py", "comparison_rules.py",
                         "graph_receipts.py", "replay.py"):
                archive.write(here / name, name)
            for package in ("tools", "src", "src/rhi", "src/rhi/tests"):
                archive.writestr(package + "/__init__.py", "")
            for name in ("offscreen_recipe.py", "readback.py"):
                path = "src/rhi/tests/" + name
                archive.write(here.parents[1] / path, path)
        else:
            archive.write(here / "verify_package.py", "__main__.py")
        archive.write(here / "verify_snapshot.py", "verify_snapshot.py")
        for name in ("measurement.py", "work_reference.py"):
            archive.write(here / name, name)
        archive.writestr("capture_features.py", f"VIEWER = {viewer_tests is not None}\n")
        for name in viewer_files:
            archive.write(viewer_tests / name, name)
        for name in ("d3d12_diagnostics.py", "rhi_diagnostics.py", "vulkan_layers.py"):
            archive.write(here.parent / name, name)
            if mode == "--compare":
                archive.write(here.parent / name, "tools/" + name)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("output", type=Path)
    parser.add_argument("--viewer-tests", type=Path, help="include the trusted Viewer reference and receipt checks")
    mode = parser.add_mutually_exclusive_group()
    mode.add_argument("--mcp", dest="mode", action="store_const", const="--mcp")
    mode.add_argument("--compare", dest="mode", action="store_const", const="--compare")
    args = parser.parse_args()
    build(args.output, args.mode, args.viewer_tests)
