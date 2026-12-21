"""Pass real, headless reports through an independent verifier and the ImGui review panel."""

import argparse
import json
from pathlib import Path
import subprocess

from run_measurement import negatives, verify
from viewer_test_support import PREFIX, require, validation_environment, validation_evidence


def run(args):
    root = args.output.resolve()
    root.mkdir(parents=True, exist_ok=False)
    report = root / "courtyard.json"
    command = [args.headless.resolve(), "--backend", args.backend, "--adapter", args.adapter,
               "--courtyard-shot", "overview", "--geometry-work", "detailed:8",
               "--measure-offscreen", "all", "2", "300", "1080", report]
    with (root / "native.log").open("wb") as log:
        result = subprocess.run(command, cwd=root, env=validation_environment(args.backend, True),
                                stdout=log, stderr=subprocess.STDOUT, timeout=120)
    text = (root / "native.log").read_text(encoding="utf-8", errors="replace")
    require(result.returncode == 0, text[-1200:])
    validation = validation_evidence(text, args.backend, True)
    events = [json.loads(line[len(PREFIX):]) for line in text.splitlines() if line.startswith(PREFIX)]
    doc = json.loads(report.read_bytes())
    header = doc["header"]
    require(header["device"] == events[0] and header["device"]["backend"] == args.backend
            and header["workload"] == events[1] and doc["summary"]["success"]
            and events[-1]["status"] == "passed", "incorrect source or incomplete run")
    doc["members"].reverse()
    verify(doc)
    negatives(doc)
    replay = root / "reversed.json"
    replay.write_text(json.dumps(doc), encoding="utf-8")
    ui = subprocess.run([args.review.resolve(), replay], cwd=root, capture_output=True, timeout=30)
    require(ui.returncode == 0, ui.stderr.decode(errors="replace"))
    selected = json.loads(ui.stdout)
    require(len(selected["selections"]) == 15 and selected["members"] == 300 and
            all(selected[k] == int(header[k]) for k in ("run", "dictionary", "cutoff")),
            "UI reviewed a different snapshot")
    selected.update(validation=validation, export=events[2])
    (root / "review.json").write_text(json.dumps(selected, indent=2), encoding="utf-8")
    print(args.backend, "headless members and 15 UI rank selections verified", selected["run"])


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--headless", type=Path, required=True)
    parser.add_argument("--review", type=Path, required=True)
    parser.add_argument("--backend", choices=("vulkan", "d3d12"), required=True)
    parser.add_argument("--adapter", required=True)
    parser.add_argument("--output", type=Path, required=True)
    run(parser.parse_args())
