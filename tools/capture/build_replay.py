"""Package the controlled runner with the inventory from this build of the registered hosts."""

import argparse
import hashlib
import json
import os
from pathlib import Path
import zipfile


def build(args):
    here = Path(__file__).resolve().parent
    tests = here.parents[1] / "src/rhi/tests"
    files = {}

    def register(key, path):
        try:
            relative = os.path.relpath(path, args.output.parent)
        except ValueError as error:
            raise SystemExit(f"Replay deployment requires {key} and the bundle on the same drive: "
                             f"{error}") from None
        files[key] = {"path": relative.replace(os.sep, "/"),
                      "sha256": hashlib.sha256(path.read_bytes()).hexdigest()}

    register("tool", args.tool)
    register("reader", args.reader)
    register("clear", args.clear)
    if args.graph:
        register("graph", args.graph)
        register("composite", args.shader)
    if args.viewer:
        register("viewer", args.viewer)
        for name in args.scene + args.detailed:
            register(name, args.viewer.parent / "shaders/SceneShaders" / (name + ".orsc"))
    if args.d3d12:
        sdk = args.clear.parent / "D3D12"
        register("agility", sdk / "D3D12Core.dll")
        if args.debug_layer:
            register("debugLayer", sdk / "d3d12SDKLayers.dll")

    inventory = dict(configuration=args.config, profiled=args.profiled, files=files,
                     backends=[b for b in ("vulkan", "d3d12") if getattr(args, b)],
                     graphBackends=args.graph_backends, measurement=args.measurement,
                     scene=args.scene, detailed=args.detailed)
    with zipfile.ZipFile(args.output, "w") as archive:
        archive.writestr("deployment.json", json.dumps(inventory, indent=2))
        archive.write(here / "replay.py", "__main__.py")
        archive.write(here / "graph_receipts.py", "graph_receipts.py")
        if args.viewer:
            archive.write(here / "viewer_receipts.py", "viewer_receipts.py")
            for script in ("run_measurement", "viewer_test_support", "courtyard_reference",
                           "work_reference", "run_courtyard_capture"):
                name = script + ".py"
                archive.write(here.parents[1] / "apps/viewer/tests" / name, name)
        for package in ("src", "src/rhi", "src/rhi/tests", "tools"):
            archive.writestr(package + "/__init__.py", "")
        for name in ("readback.py", "offscreen_recipe.py"):
            archive.write(tests / name, "src/rhi/tests/" + name)
        for name in ("vulkan_layers.py", "d3d12_diagnostics.py", "rhi_diagnostics.py"):
            archive.write(here.parent / name, "tools/" + name)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    for field in ("output", "tool", "reader", "clear", "graph", "shader"):
        parser.add_argument("--" + field, type=Path, required=field not in ("graph", "shader"))
    parser.add_argument("--viewer", type=Path)
    parser.add_argument("--measurement", action="store_true")
    for group in ("scene", "detailed"):
        parser.add_argument("--" + group, nargs="+", default=[])
    parser.add_argument("--config", required=True)
    parser.add_argument("--graph-backends", nargs="*", default=[])
    for flag in ("vulkan", "d3d12", "debug-layer", "profiled"):
        parser.add_argument("--" + flag, action="store_true")
    build(parser.parse_args())
