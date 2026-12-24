"""Bundle the independent reader with native diagnostics and frozen report verification."""

from pathlib import Path
import sys
import zipfile


def build(destination, compare=False):
    here = Path(__file__).resolve().parent
    with zipfile.ZipFile(destination, "w") as archive:
        if compare:
            archive.write(here / "compare.py", "__main__.py")
            for name in ("verify_package.py", "comparison_sources.py", "comparison_rules.py",
                         "viewer_receipts.py", "graph_receipts.py", "replay.py"):
                archive.write(here / name, name)
            for name in ("viewer_test_support.py", "run_courtyard_capture.py"):
                archive.write(here.parents[1] / "apps/viewer/tests" / name, name)
            for package in ("tools", "src", "src/rhi", "src/rhi/tests"):
                archive.writestr(package + "/__init__.py", "")
            for name in ("offscreen_recipe.py", "readback.py"):
                path = "src/rhi/tests/" + name
                archive.write(here.parents[1] / path, path)
        else:
            archive.write(here / "verify_package.py", "__main__.py")
        archive.write(here / "verify_snapshot.py", "verify_snapshot.py")
        for name in ("run_measurement.py", "work_reference.py", "courtyard_reference.py"):
            archive.write(here.parents[1] / "apps/viewer/tests" / name, name)
        for name in ("d3d12_diagnostics.py", "rhi_diagnostics.py", "vulkan_layers.py"):
            archive.write(here.parent / name, name)
            if compare:
                archive.write(here.parent / name, "tools/" + name)


if __name__ == "__main__":
    build(sys.argv[1], "--compare" in sys.argv[2:])
