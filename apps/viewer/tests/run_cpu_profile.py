"""Exercise Viewer CPU profiling and the independent execution reader on one pinned adapter."""

import argparse
import hashlib
import json
from pathlib import Path
import subprocess
import sys

from viewer_test_support import PREFIX, artifact_hashes, require, validation_environment, validation_evidence


STEPS = ("publish", "initial", "move", "repeat", "alternate")
SCENARIOS = ("failed-edit", "cancel", "standalone")
MEASUREMENT_MODES = ("cpu", "counters", "profile", "both")
# Two transitions for the composite, a capture source transition and host visibility.
OUTPUT_BARRIERS = 4


def verify_tree(profile, step, enabled):
    scopes = profile["scopes"]
    require(profile["clockReads"] == 2 * len(scopes), "unmatched clock reads")
    if not enabled:
        require(not scopes, "counter-only run read time")
        return
    names = [s["name"] for s in scopes]
    require(names and names[0] == "operation" and profile["ticksPerSecond"] > 0, "missing host scope")
    children = [0] * len(scopes)
    for i, scope in enumerate(scopes):
        parent = scope["parent"]
        require(scope["begin"] <= scope["end"], "backwards clock")
        if i:
            require(parent < i and scopes[parent]["begin"] <= scope["begin"]
                    and scope["end"] <= scopes[parent]["end"], "invalid parent")
            children[parent] += scope["end"] - scope["begin"]
    for scope, child in zip(scopes, children):
        require(scope["end"] - scope["begin"] - child == scope["self"], "wrong self time")
    outputs = step in ("initial", "move", "repeat")
    require(names.count("record") == (step != "failed-edit") + outputs
            and names.count("submit") == (step not in ("failed-edit", "cancel")) + outputs,
            "wrong recording or submission coverage")
    if step in STEPS:
        for name in ("scene", "freeze", "build", "compile", "poll", "wait"):
            require(names.count(name) == 1, f"missing or duplicate {name} in {step}")
    require(names.count("edit") == (step in ("failed-edit", "move")), "wrong edit coverage")


def verify_counters(item, counters):
    step = item["step"]
    if step == "failed-edit":
        require(counters["work.failedEdits"] == counters["work.overrideChecks"] == 1
                and counters["work.failedSection"] == 2 and "work.failureKind" in counters
                and "work.freeEntries" not in counters
                and "publication.uploadBytes" not in counters, "failed edit became a submission")
        return
    require(counters["graph.passes"] > 0 and counters["graph.barriers"] > 0
            and counters["graph.dispatchGroups"] >= counters["graph.dispatches"]
            and counters["graph.bufferCopyBytes"] >= 0, "missing command counts")
    if "publication" not in item:
        return
    receipt = item["publication"]
    require(counters["publication.uploadBytes"] == receipt["bytes"] and
            [counters["publication." + key] for key in
             ("instanceUploads", "geometryTableUploads", "materialUploads", "mapUploads")]
            == receipt["uploads"], "wrong upload projection")
    require(counters["work.instanceSlots"] == counters["work.mapInstanceSlots"] == 2
            and counters["work.mapSections"] == 4
            and counters["work.dirtyInstances"] == receipt["uploads"][0], "wrong freeze work")
    if "view" in item:
        require(counters["work.rasterSlots"] == counters["work.enabledInstances"] == 2 and
                counters["work.rasterSections"] == counters["raster.draws"] ==
                counters["graph.draws"] == item["draws"] == 4, "wrong raster work")
    if "imageHash" in item:
        require(counters["output.passes"] == counters["output.draws"] == 1
                and counters["output.barriers"] == OUTPUT_BARRIERS
                and counters["output.dispatches"] == counters["output.dispatchGroups"] ==
                counters["output.bufferCopyBytes"] == 0,
                "wrong output work")
    else:
        require("output.draws" not in counters, "invented output")


def verify_scene(items):
    published = [i["publication"] for i in items if "publication" in i]
    require([p["sequence"] for p in published] == [1, 2, 3, 4, 5] and
            [p["bytes"] for p in published[1:]] == [0, 112, 0, 0] and
            published[2]["uploads"] == [1, 0, 0, 0] and
            published[1]["revision"] + 1 == published[2]["revision"] ==
            published[3]["revision"] == published[4]["revision"], "wrong publication sequence")
    require(items[1]["imageHash"] != items[2]["imageHash"] == items[3]["imageHash"]
            and items[3]["view"] != items[4]["view"] and "imageHash" not in items[4],
            "move, repeat or view change missing")


def verify(mode, items, steps=STEPS):
    require([i["step"] for i in items] == list(steps), "unexpected attempt order")
    if steps == STEPS:
        verify_scene(items)
    else:
        require(all("publication" not in i and "view" not in i for i in items),
                "test-only attempt fabricated a scene submission")
    used = set()
    previous = 0
    for item in items:
        step = item["step"]
        profile = item.get("profile")
        reader = item.get("reader")
        require(bool(reader) == (mode in ("both", "reader")) and
                bool(profile) == (mode not in ("off", "reader")), "mode leaked a consumer")
        if profile:
            verify_tree(profile, step, mode != "counters")
            require(profile["operation"] == profile["links"]["operation"], "wrong CPU identity")
            if mode != "cpu":
                verify_counters(item, profile["counters"])
            else:
                require(not profile["counters"], "scope-only run wrote counters")
        if reader and profile:
            require(reader == profile["links"], "consumers disagree")
        if mode == "off":
            continue
        links = reader or profile["links"]
        require(links["run"] and links["run"] == (items[0].get("reader") or items[0]["profile"]["links"])["run"]
                and links["operation"] and links["operation"] not in used,
                "missing or duplicate operation")
        used.add(links["operation"])
        require(("execution" in links) == (step != "failed-edit") and
                ("output" in links) == ("imageHash" in item), "incorrect recorded graphs")
        for role in ("execution", "output"):
            graph = links.get(role)
            if graph is None:
                continue
            require(graph["graph"] and graph["graph"] not in used, "reused graph ID")
            used.add(graph["graph"])
            if step == "cancel":
                require(graph["cancelled"] and not graph["submission"] and "point" not in graph,
                        "cancelled graph fabricated a point")
                continue
            require(not graph["cancelled"] and graph["submission"] and graph["submission"] not in used,
                    "missing or duplicate submit attempt")
            used.add(graph["submission"])
            point = graph["point"]
            require(point["device"] == 1 and point["queue"] == "graphics" and point["value"] > previous,
                    "point not in graphics submission order")
            previous = point["value"]
            if role == "execution" and "publication" in item:
                require(point["value"] == item["publication"]["point"], "wrong publication point")
            if role == "output":
                require(graph["producerPoint"] == item["publication"]["point"] and
                        graph["colorRevision"] == item["colorRevision"], "wrong imported color")
    return [{k: v for k, v in item.items() if k not in ("reader", "profile")} for item in items]


def run(args, scenarios=False):
    program = (args.scenarios if scenarios else args.viewer).resolve()
    env = validation_environment(args.backend, args.strict_validation)
    output = args.output / "scenarios" if args.output and scenarios else args.output
    if output:
        output.mkdir(parents=True, exist_ok=False)

    def command(mode):
        if scenarios:
            return [str(program), args.backend, mode] + ([args.adapter] if args.adapter else [])
        return [str(program), "--backend", args.backend, "--profile-offscreen", mode] + (
            ["--adapter", args.adapter] if args.adapter else [])

    def artifacts():
        if scenarios:
            return {program.name: hashlib.sha256(program.read_bytes()).hexdigest()}
        return artifact_hashes(program, overlay=False)

    manifest = {"artifacts": artifacts(), "runs": {}}
    modes = ["off", "reader"]
    if not args.removed:
        modes.extend(MEASUREMENT_MODES)
    for mode in modes:
        proc = subprocess.run(command(mode), stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                              env=env, timeout=45)
        if output:
            (output / (mode + ".log")).write_bytes(proc.stdout)
        if proc.returncode == 77 and not args.strict_validation:
            return 77
        text = "\n".join(proc.stdout.decode("utf-8", errors="replace").splitlines()) + "\n"
        require(proc.returncode == 0, f"{mode} exited with {proc.returncode}: {text[-800:]}")
        records = [json.loads(line[len(PREFIX):]) for line in text.splitlines() if line.startswith(PREFIX)]
        require(records[-1] == {"event": "complete", "status": "passed"}, "shutdown failed")
        device = records[0]
        adapter = device["adapter"]
        require(device["backend"] == args.backend and device == manifest.setdefault("device", device)
                and (not args.adapter or args.adapter.lower() in (adapter.get("luid"), adapter.get("uuid"))),
                "wrong adapter or configuration")
        items = records[1:-1]
        business = verify(mode, items, SCENARIOS if scenarios else STEPS)
        require(business == manifest.setdefault("business", business), "profiling changed the workload")
        manifest["runs"][mode] = {"records": items,
                                  "validation": validation_evidence(text, args.backend, args.strict_validation)}
        print(f"{mode}: {args.backend} {adapter['name']} {len(items)} attempts verified")
    if args.removed:
        for mode in MEASUREMENT_MODES:
            proc = subprocess.run(command(mode), stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                                  env=env, timeout=45)
            if output:
                (output / f"removed-{mode}.log").write_bytes(proc.stdout)
            require(proc.returncode != 0 and b"Viewer built without CPU profiling" in proc.stdout
                    and b"offscreen-attempt" not in proc.stdout,
                    f"removed build did not reject {mode} before the workload")
    require(artifacts() == manifest["artifacts"], "deployed artifacts changed")
    if output:
        (output / "manifest.json").write_text(json.dumps(manifest, indent=2) + "\n", encoding="utf-8")
    return 0


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--viewer", type=Path, required=True)
    parser.add_argument("--scenarios", type=Path, help="also run the separate failure and cancellation tests")
    parser.add_argument("--backend", choices=("vulkan", "d3d12"), required=True)
    parser.add_argument("--adapter")
    parser.add_argument("--removed", action="store_true", help="check a build without CPU instrumentation")
    parser.add_argument("--strict-validation", action="store_true")
    parser.add_argument("--output", type=Path)
    try:
        args = parser.parse_args()
        status = run(args)
        if not status and args.scenarios:
            status = run(args, scenarios=True)
        sys.exit(status)
    except (KeyError, ValueError, OSError, subprocess.TimeoutExpired) as error:
        sys.exit(f"CPU profile check failed: {error}")
