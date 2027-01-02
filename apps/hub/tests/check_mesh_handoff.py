"""Check a fixed or interactive Hub cycle from a saved native log."""

import argparse
import json
from pathlib import Path
import re
import sys

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "viewer/tests"))
from courtyard_dynamics import verify_interactive
from scene_consumption import check_device, records, verify_run
from viewer_test_support import PREFIX, require, validation_evidence
from tools.d3d12_diagnostics import d3d12_evidence
from tools.window_checks import read_releases


# Each entry follows a fresh Hub window. The missing resolve must fail before publication.
VISITS = ("direct", "mesh", "missing", "mesh", "direct")
INTERACTIVE = ("direct", "mesh", "direct")


def split_visits(text, count=len(VISITS)):
    number = 0
    current = None
    closed = False
    lines = []
    for line in text.splitlines():
        if line.startswith("Hub run "):
            marker = re.fullmatch(r"Hub run (\d+) (begin|end) (Hub|Viewer)(.*)", line)
            require(marker and not closed, "invalid dispatch marker")
            index, edge, app, result = marker.groups()
            if edge == "begin":
                number += 1
                require(int(index) == number and not current and not result
                        and app == ("Hub" if number % 2 else "Viewer"), "unexpected visit")
                current = app
                lines = []
            else:
                require(int(index) == number and current == app, "mismatched visit end")
                yield number, app, "\n".join(lines), result
                current = None
        elif line == "Hub closed":
            require(not current and not closed, "unexpected Hub close")
            closed = True
        elif current:
            lines.append(line)
        else:
            require(not line.startswith((PREFIX, "Hub launch ", "Hub request ")), "unowned record")
    require(closed and not current and number == 2 * count + 1, "incomplete Hub cycle")


def verify_cycle(text, backend, adapter, strict=False, interactive=False):
    label = "Vulkan" if backend == "vulkan" else "D3D12"
    plan = INTERACTIVE if interactive else VISITS
    owners = set()
    visits = []
    for number, app, part, result in split_visits(text, len(plan)):
        rows = records(part)
        launch = [line for line in part.splitlines() if line.startswith("Hub launch ")]
        if strict and app == "Hub" and backend == "d3d12":
            # The explicit target adapter also creates a short-lived enumeration instance.
            evidence = d3d12_evidence(part, instances=2, allowed_warnings=())
            require(evidence["status"] == "passed", evidence.get("error", "Hub validation failed"))
        else:
            validation_evidence(part, backend, strict)
        if app == "Hub":
            require(not result and not rows and not launch
                    and f"Hub request backend={label} adapter={adapter}" in part.splitlines()
                    and f"Origo Hub | {label} |" in part and "passes 2" in part,
                    f"bad Hub visit {number}")
            generation = 1
        else:
            recipe = plan[number // 2 - 1]
            failed = recipe == "missing"
            producer = "mesh" if failed else recipe
            scene_option = "--courtyard --animation-time 0" if interactive else "--courtyard-shot overview"
            option = " --scene-producer mesh" if producer == "mesh" else ""
            statistics = interactive and producer == "mesh"
            if statistics:
                option += " --geometry-work auto"
            command = (f"Hub launch origo-viewer.exe --backend {backend} --adapter {adapter}"
                       f" {scene_option}{option} --window-diagnostics")
            require(launch == [command] and part.index(command) < part.index(PREFIX),
                    f"wrong launch {number}")
            if failed:
                device = check_device(rows, backend, adapter, producer)
                require(rows[-1] == device and "cannot open required scene shader" in part
                        and "ResolveVisibility.orsc" in part, "missing rejection or fallback")
                visit = dict(schemaVersion=1, producer=producer, backend=backend,
                             adapter=device["adapter"], rejected=True, frames=[])
                generation = None
            elif interactive:
                visit = verify_interactive(rows, backend, adapter, producer, statistics)
                scene = visit["scene"]
                generation = 1
            else:
                visit = verify_run(rows, backend, adapter, producer, True)
                scene = visit["frames"][0]["scene"]
                generations = [f["generation"] for f in visit["frames"] if f["output"]]
                require(generations[0] == 1, "stale swapchain")
                generation = generations[-1]
            if not failed:
                require(scene not in owners, "scene reused across Viewer visits")
                owners.add(scene)
            require(result == (f" exit={int(failed)} threadQuit=0 cleanupFailed=0 backend={label}"
                               f" adapter={visit['adapter']['name']}"), "wrong Viewer result")
            visits.append(dict(visit, run=number, host="hub", command=command))
        if generation:
            releases = read_releases(part)
            last = max(releases, default=0)
            require((not interactive or app == "Hub" or last == 1)
                    and last >= generation and sorted(releases) == list(range(1, last + 1))
                    and releases[last]["reason"] == "shutdown", f"unsettled visit {number}")
    return visits


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("log", type=Path)
    parser.add_argument("--backend", required=True, choices=("vulkan", "d3d12"))
    parser.add_argument("--adapter", required=True)
    parser.add_argument("--strict-validation", action="store_true")
    parser.add_argument("--interactive", action="store_true", help="Direct, Mesh Statistics, Direct")
    args = parser.parse_args()
    text = args.log.read_text(encoding="utf-8", errors="replace")
    print(json.dumps(verify_cycle(text, args.backend, args.adapter,
                                  args.strict_validation or args.interactive, args.interactive)))


if __name__ == "__main__":
    main()
