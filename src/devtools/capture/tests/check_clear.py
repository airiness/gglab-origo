"""Run the production exporter and verify its moved package in isolated processes."""

import argparse
import json
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[4]
sys.path.insert(0, str(ROOT))

from src.rhi.tests import offscreen_recipe
from src.rhi.tests.readback import capture, NO_ADAPTER


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--exe", type=Path, required=True)
    parser.add_argument("--tool", type=Path, required=True)
    parser.add_argument("--reader", type=Path, required=True)
    parser.add_argument("--backend", choices=("vulkan", "d3d12"), required=True)
    parser.add_argument("--adapter", type=offscreen_recipe.adapter_id)
    parser.add_argument("--strict-validation", action="store_true")
    args = parser.parse_args()
    args.ctest = True
    args.row_alignment = 256
    args.recipe = offscreen_recipe.RECIPES / "red-cyan.json"
    with tempfile.TemporaryDirectory() as directory:
        root = Path(directory)
        moved = root / "relocated"
        with tempfile.TemporaryDirectory(dir=root) as source:
            args.output = Path(source) / "source"
            if capture(args)["status"] == "skipped":
                return NO_ADAPTER
            report = offscreen_recipe.verify(args.output, args.recipe, strict=args.strict_validation)
            package = Path(source) / "package"
            subprocess.run([args.tool, "pack-clear", args.output, args.recipe, package], check=True)
            package.rename(moved)
        subprocess.run([args.tool.resolve(), "inspect", moved], cwd=root, check=True)
        reader = shutil.copyfile(args.reader, root / "reader.pyz")
        command = [sys.executable, "-I", "-B", "-S", reader, moved]
        if args.strict_validation:
            command.append("--strict-validation")
        result = json.loads(subprocess.check_output(command, cwd=root))
        if (result["backend"] != args.backend or result["device"] != report["device"]["name"]
                or [frame["matched"] for frame in result["frames"]] != [35, 35]
                or [int(frame["point"]) for frame in result["frames"]] !=
                [frame["completion"]["value"] for frame in report["frames"]]):
            raise ValueError("Independent reader and original run disagree")
        print(json.dumps(result))
    return 0


if __name__ == "__main__":
    sys.exit(main())
