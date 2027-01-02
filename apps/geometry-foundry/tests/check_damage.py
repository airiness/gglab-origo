"""Mutate fresh copies of genuine recordings, never the producer's directory."""

import argparse
import hashlib
import json
from pathlib import Path
import shutil
import subprocess
import sys


def damage(root, name):
    if name in {"geometry", "material", "index", "gap", "early"}:
        view = {"geometry": "view-2", "index": "view-2", "material": "view-3",
                "gap": "view-5", "early": "early"}[name]
        path = root / view
        payload = path / "execution.json"
        doc = json.loads(payload.read_bytes())
        scene = doc["scene"]
        sample = scene["section"]
        check = scene["results"]["check"]
        if name == "early":
            sample["binding"]["geometry"]["slot"] = 1
        elif name == "geometry":
            sample["binding"]["geometry"]["slot"] = check["geometry"]["slot"] = 0
        elif name == "index":
            sample["indices"][0] = check["indices"][0] = 7
        elif name == "material":
            prior = json.loads((root / "view-1/execution.json").read_bytes())["scene"]["section"]
            sample["binding"]["overrideMaterial"] = prior["binding"]["overrideMaterial"]
            sample["binding"]["effectiveMaterial"] = check["material"] = prior["binding"]["effectiveMaterial"]
            sample["linearRgba"] = prior["linearRgba"]
        else:
            scene["edit"] = None
        raw = json.dumps(doc, separators=(",", ":")).encode()
        payload.write_bytes(raw)
        manifest = path / "manifest.json"
        meta = json.loads(manifest.read_bytes())
        meta["artifacts"][0].update(bytes=str(len(raw)), sha256=hashlib.sha256(raw).hexdigest())
        manifest.write_text(json.dumps(meta), encoding="utf-8")
        return

    if name == "pixel":
        image = root / "color.rgba"
        image.write_bytes(bytes(4) + image.read_bytes()[4:])
        return
    path = root / "replay.json"
    run = json.loads(path.read_bytes())
    if name == "submission":
        run["publications"][1]["graph"][1] += 1000
    elif name == "box":
        del run["meshes"][0]["box"]
    elif name == "increment":
        del run["edits"][-2]
    elif name == "generation":
        run["edits"][-1]["id"][2] = 1
    elif name == "birth":
        run["births"].append(run["births"][-1])
    elif name == "wait":
        next(d for d in run["drained"] if d["reason"] == "intermediate")["sequence"] = 2
    elif name == "order":
        run["drained"].reverse()
    elif name == "late":
        next(d for d in run["drained"] if d["reason"] == "recovery")["afterAttempt"] += 1
    elif name == "lease":
        other = run["publications"][1]
        attempt = next(a for a in run["attempts"] if "released" in a)
        attempt["released"] = dict(source=2, producer=other["point"], color=other["color"])
    elif name == "pure":
        run["publications"][2]["draws"] = 0
    elif name == "retry":
        run["attempts"] = [a for a in run["attempts"] if a["result"] != "retry"]
    path.write_text(json.dumps(run), encoding="utf-8")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    for argument in ("reader", "bindings", "slot", "odd", "mapping", "expanded", "destination"):
        parser.add_argument(argument, type=Path)
    args = parser.parse_args()
    validator = Path(__file__).resolve().parents[1] / "tools/check_offscreen.py"
    args.destination.mkdir()
    for plan, cases in (
            ("bindings", {"geometry": "view 2 geometry", "index": "view 2 first index",
                          "material": "view 3 material", "submission": "view 2 graph",
                          "gap": "override gap 5", "box": "view 1 box",
                          "increment": "accepted edit revisions [8]", "pixel": "pixel 0,0",
                          "early": "early inputs"}),
            ("slot", {"generation": "instance of object 1025", "birth": "births",
                      "wait": "intermediate", "pure": "intermediate", "retry": "lease retry",
                      "order": "A completion", "late": "unsettled retry", "lease": "wrong color lease"}),
            ("mapping", {"substitute": "burst pixel"}),
            ("expanded", {"substitute": "burst pixel"})):
        for name, message in [("original", ""), *cases.items()]:
            root = args.destination / f"{plan}-{name}"
            shutil.copytree(getattr(args, plan), root)
            if name == "substitute":
                shutil.copyfile(args.odd / "color.rgba", root / "color.rgba")
            elif name != "original":
                damage(root, name)
            cmd = [sys.executable, "-I", "-B", "-S", validator, root, plan, "capture", args.reader]
            result = subprocess.run(cmd, capture_output=True, text=True)
            text = (result.stdout + result.stderr).strip()
            print(plan, name, result.returncode, text, flush=True)
            expected = 0 if name == "original" else 3 if name in ("gap", "box", "increment") else 1
            if result.returncode != expected or message not in text:
                return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
