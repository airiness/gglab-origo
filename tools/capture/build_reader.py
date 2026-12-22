"""Bundle the independent reader with the existing native diagnostic rules."""

from pathlib import Path
import sys
import zipfile


def build(destination):
    here = Path(__file__).resolve().parent
    with zipfile.ZipFile(destination, "w") as archive:
        archive.write(here / "verify_package.py", "__main__.py")
        for name in ("d3d12_diagnostics.py", "rhi_diagnostics.py", "vulkan_layers.py"):
            archive.write(here.parent / name, name)


if __name__ == "__main__":
    build(sys.argv[1])
