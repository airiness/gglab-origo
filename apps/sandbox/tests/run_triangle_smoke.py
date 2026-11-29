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


def run(sandbox, backend, compare_graph=False):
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
        if compare_graph:
            graph_output = output / "graph"
            args.output = graph_output
            args.execution = "graph"
            graph = runner.capture(args, launch_from_path=True)
            graph_frame, = graph["frames"]
            if (report["executionPath"] != "manual" or graph["executionPath"] != "graph"
                    or any(report["device"][field] != graph["device"][field] for field in ("uuid", "luid"))
                    or frame["completion"]["value"] != 1 or graph_frame["completion"]["value"] != 1
                    or frame["offsetBytes"] != graph_frame["offsetBytes"]
                    or frame["rowPitchBytes"] != graph_frame["rowPitchBytes"]):
                raise ValueError("DrawTriangle did not exercise distinct paths with one submission and the same footprint")
            if (output / frame["artifact"]).read_bytes() != (graph_output / graph_frame["artifact"]).read_bytes():
                raise ValueError("Manual and graph DrawTriangle pixels differ")
            plan = graph_frame["graphDump"]
            if (plan.count("barrier ") != 3 or "Undefined -> ColorAttachment" not in plan
                    or "ColorAttachment -> CopySource" not in plan
                    or "CopyWrite@Copy -> HostRead@Host" not in plan):
                raise ValueError("Graph did not record the three required barrier scopes")
        comparison = frame["comparison"]
        print(f"{backend} DrawTriangle: {comparison['matched']}/{comparison['total']} pixels")
        return 0


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--sandbox", required=True, type=Path)
    parser.add_argument("--backend", required=True, choices=("vulkan", "d3d12"))
    parser.add_argument("--compare-graph", action="store_true")
    args = parser.parse_args()
    try:
        return run(args.sandbox, args.backend, args.compare_graph)
    except (OSError, ValueError) as error:
        print(f"DrawTriangle smoke test failed: {error}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    sys.exit(main())
