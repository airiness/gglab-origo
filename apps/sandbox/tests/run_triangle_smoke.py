"""Run the deployed DrawTriangle recipe from a separate working directory."""

import argparse
import json
from pathlib import Path
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[3]
if not __package__:
    sys.path.insert(0, str(ROOT))

from apps.sandbox.tools import run_clear_recipe as runner


NO_ADAPTER_EXIT_CODE = 77


def is_no_adapter(report):
    error = report.get("backendError", {})
    return (report.get("sandboxExitCode") == 1
            and error.get("operation") == "adapter selection"
            and error.get("message") == "no adapter meets the offscreen device requirements"
            and error.get("backendCode") is None and error.get("frameIndex") is None)


def run(sandbox, backend):
    shader = sandbox.resolve().parent / "shaders" / "ToolchainSample" / "DrawTriangle.orsc"
    if not shader.is_file():
        raise ValueError(f"Missing deployed shader: {shader}")
    with tempfile.TemporaryDirectory(prefix="origo-triangle-") as directory:
        output = Path(directory)
        args = argparse.Namespace(
            sandbox=sandbox, backend=backend, output=output,
            recipe=ROOT / "apps/sandbox/recipes/draw-triangle.json",
            strict_validation=False, adapter=None, row_alignment=None)
        try:
            report = runner.capture(args, launch_from_path=True)
        except ValueError as error:
            report = json.loads((output / "manifest.json").read_text(encoding="utf-8"))
            log_name = report.get("loader", {}).get("log")
            if log_name and (output / log_name).is_file():
                print((output / log_name).read_text(encoding="utf-8", errors="replace"),
                      file=sys.stderr, end="")
            if is_no_adapter(report):
                print(f"Skipped: {error}")
                return NO_ADAPTER_EXIT_CODE
            raise
        frame, = report["frames"]
        comparison = frame["comparison"]
        print(f"{backend} DrawTriangle: {comparison['matched']}/{comparison['total']} pixels")
        return 0


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--sandbox", required=True, type=Path)
    parser.add_argument("--backend", required=True, choices=("vulkan", "d3d12"))
    args = parser.parse_args()
    try:
        return run(args.sandbox, args.backend)
    except (OSError, ValueError) as error:
        print(f"DrawTriangle smoke test failed: {error}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    sys.exit(main())
