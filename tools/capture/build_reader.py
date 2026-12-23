"""Bundle the independent reader with native diagnostics and frozen report verification."""

from pathlib import Path
import sys
import zipfile


def build(destination):
    here = Path(__file__).resolve().parent
    with zipfile.ZipFile(destination, "w") as archive:
        archive.write(here / "verify_package.py", "__main__.py")
        archive.write(here / "verify_snapshot.py", "verify_snapshot.py")
        for name in ("run_measurement.py", "work_reference.py", "courtyard_reference.py"):
            archive.write(here.parents[1] / "apps/viewer/tests" / name, name)
        for name in ("d3d12_diagnostics.py", "rhi_diagnostics.py", "vulkan_layers.py"):
            archive.write(here.parent / name, name)


if __name__ == "__main__":
    build(sys.argv[1])
