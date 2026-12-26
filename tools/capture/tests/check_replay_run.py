"""Exercise controlled replay from a deployed bundle with fixed registry inputs."""

import argparse
import json
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
from unittest.mock import patch
import zipfile

ROOT = Path(__file__).resolve().parents[3]
sys.path[:0] = [str(ROOT / "tools/capture"), str(ROOT)]
import replay
from tools.d3d12_diagnostics import CLEAR_VALUE_WARNING

CLEAR = "offscreen-clear"
GRAPH = "independent-graph"
MISSING = "luid:ffffffffffffffff"


def require(condition, reason):
    if not condition:
        raise AssertionError(reason)


def invoke(cmd, code=0):
    result = subprocess.run(cmd, capture_output=True, timeout=120)
    require(result.returncode == code, (cmd, result.returncode, result.stdout, result.stderr))
    return result.stdout


def compare(tool, left, right, output, expected, *options):
    command = [sys.executable, "-B", "-I", "-S", tool.with_name("capture-compare.pyz"),
               left, right, "--output", output, *options]
    summary = json.loads(invoke(command, expected))
    report = json.loads((output / "comparison.json").read_bytes())
    require(report["status"] == summary["status"], summary)
    for side, path in (("left", left), ("right", right)):
        ref = report[side]
        require(ref["source"] == str(path) and
                ref["files"]["replay.json"] == replay.digest(path / "replay.json"), side)
        if ref["review"] == "read":
            require(ref["strictValidation"] is (ref["validation"]["status"] == "passed") and
                    ref["conditions"]["validation"] == ref["validation"]["mode"], "Unverified validation mode")
        for entry in ref["packages"]:
            require(entry["manifestSha256"] == replay.digest(path / entry["path"] / "manifest.json"), side)
    return report


def check_replay_conflicts(tool, reference, repeat, out):
    original = json.loads((repeat / "replay.json").read_bytes())

    def reject(label, *, native=None, **changes):
        candidate = out / label / "candidate"
        shutil.copytree(repeat, candidate)
        if native is not None:
            log = candidate / "native.log"
            log.write_bytes(native)
            changes["log"] = dict(original["log"], sha256=replay.digest(log))
        (candidate / "replay.json").write_bytes(json.dumps(dict(original, **changes)).encode())
        result = compare(tool, reference, candidate, out / label / "comparison", 1)
        require(result["right"]["review"] == "invalid" and not result["questions"], label)
        return result["right"]

    # The root replay record has no parent digest. Every referenced file does.
    reject("null-check", checkSha256=None)
    reject("null-log", log=dict(original["log"], sha256=None))
    if "image" in original:
        reject("null-image", image=dict(original["image"], sha256=None))
        reject("malformed-image", image=dict(original["image"], sha256="invalid"))

    if original["case"] == GRAPH:
        actual = original["actual"]
        device = dict(actual["device"], driver={"version": "changed"})
        changed = reject("driver", actual=dict(actual, device=device))
        require("native actual" in changed["diagnostic"], "Driver conflict missed in native log")
        deployment = dict(original["deployment"])
        del deployment["graph"]
        missing = reject("deployment", deployment=deployment)
        require("replay.json#/deployment/graph" in missing["missing"], "Missing graph host not identified")

    # Preserve the recorded status while contradicting the actual native evidence.
    evidence = dict(original["validation"])
    if evidence["mode"] == "sync":
        evidence["observedDeviceLayers"] = []
    elif evidence["mode"] == "debug-layer":
        evidence["observedMessageCounts"] = dict(evidence["observedMessageCounts"], device=[False])
    else:
        evidence["status"] = "passed"
    reject("summary", validation=evidence)
    reject("request", strictValidation=not original["strictValidation"])
    reject("request-type", strictValidation=int(original["strictValidation"]))
    if original["case"] == CLEAR:
        return
    reject("settings", validationSettings={**original["validationSettings"], "unexpected": "1"})
    # A matching digest cannot make a native failure into a successful validation.
    raw = (repeat / "native.log").read_bytes()
    vulkan = original["conditions"]["backend"] == "vulkan"
    if original["strictValidation"]:
        marker = b"VK_LAYER_KHRONOS_validation" if vulkan else b"ORIGO_D3D12_VALIDATION device checked"
        require(marker in raw, "Missing native validation evidence in control")
        reject("no-proof", native=raw.replace(marker, b"removed"))
    if vulkan:
        diagnostic = b"Validation Error: unexpected access"
    elif original["strictValidation"]:
        diagnostic = f"ORIGO_D3D12_VALIDATION device allowed warning {CLEAR_VALUE_WARNING} clear value".encode()
    else:
        diagnostic = b"GPU completion unconfirmed"
    reject("native", native=raw + b"\n" + diagnostic + b"\n")


def request(cases, case, api, adapter, config):
    recipe = dict(cases[case]["template"])
    binding = "VulkanMutableV1" if api == "vulkan" else "D3d12DirectV1"
    recipe["conditions"] = dict(backend=api, adapter=adapter, configuration=config,
                                binding="none" if case == CLEAR else binding, fallback="none")
    return recipe


def source(case):
    return ROOT / {CLEAR: "src/rhi/tests/recipes/red-cyan.json",
                   GRAPH: "src/devtools/capture/recipes/quadrants-clear.json",
                   "viewer-courtyard": "src/devtools/capture/recipes/reverse.json",
                   "viewer-measurement": "src/devtools/capture/recipes/overview.json"}[case]


def launch(bundle, recipe, out, stage="complete", strict=False, env=None, input_path=None):
    path = out.with_suffix(".json")
    replay.save(path, recipe)
    cmd = [sys.executable, "-B", "-I", "-S", bundle, path, input_path or source(recipe["case"]),
           "--output", out]
    if strict:
        cmd.append("--strict-validation")
    if env:
        cmd.extend(["--environment", env])
    passed = stage == "complete"
    report = json.loads(invoke(cmd, 0 if passed else 1))
    require(report == json.loads((out / "replay.json").read_bytes()) and
            report["schema"] == "origo.replay-result/1" and report["stage"] == stage and
            report["status"] == ("passed" if passed else "failed"), report)
    if stage not in ("complete", "host"):
        require(report["run"] is None and not report["submissions"] and "log" not in report
                and "hostExitCode" not in report and not report["packages"], report)
    if not passed:
        require(report["error"], report)
    return report


def relocation_plan(root, bundle, files):
    # External runtime directories can be siblings or ancestors of the build. Keep the
    # original bundle intact and give every relative path enough room under a fresh root.
    paths = {key: Path(item["path"]) for key, item in files.items()}
    depth = max(path.parts.count("..") for path in paths.values())
    if depth >= len(bundle.parents) or any(path.anchor for path in paths.values()):
        raise SystemExit("Replay relocation requires paths relative to the bundle on one drive")
    directory = root / bundle.parent.relative_to(bundle.parents[depth])
    targets = {key: (directory / path).resolve() for key, path in paths.items()}
    if any(root not in path.parents for path in targets.values()):
        raise SystemExit("Replay deployment escapes the relocation directory")
    return directory / bundle.name, targets


def contracts(args, out, cases, inventory, paths):
    check_discovery(out)
    bundle = args.bundle
    root = out / "relocated"
    moved, targets = relocation_plan(root, bundle, inventory["files"])
    api = inventory["backends"][0]
    config = inventory["configuration"]
    recipe = request(cases, CLEAR, api, MISSING, config)
    different = "Release" if config != "Release" else "Debug"
    bad = dict(recipe, conditions=dict(recipe["conditions"], configuration=different))
    # Stop after preflight so the installed checker exercises frozen absolute paths without a GPU.
    control = launch(bundle, bad, out / "configuration", "requirements")
    relocated = launch(bundle, bad, out / "重跑 🧪", "requirements")
    require(relocated["checkSha256"] == control["checkSha256"],
            "Output path changed the recipe, input digest or resolved plan")
    for name in ("viewer-courtyard", "viewer-measurement"):
        if "viewer" not in inventory["files"] or (name == "viewer-measurement" and not inventory["measurement"]):
            launch(bundle, request(cases, name, api, MISSING, config), out / name, "requirements")
    launch(bundle, dict(recipe, executable="unregistered"), out / "command", "recipe")
    launch(bundle, recipe, out / "input", "recipe", input_path=source(GRAPH))
    launch(bundle, recipe, out / "declaration", "recipe", env=source(CLEAR))
    for target in (out, out / "configuration" / "nested"):
        invoke([sys.executable, "-I", "-S", bundle, out / "input.json", source(CLEAR),
                "--output", target], 1)
    require(not (out / "replay.json").exists() and not target.exists(), "Overwrote an existing run")

    # A relocated build is incomplete, then contains a wrong image. Never alter the real deployment.
    root.mkdir()
    moved.parent.mkdir(parents=True, exist_ok=True)
    shutil.copyfile(bundle, moved)
    for key in ("tool", "reader", "clear", "graph", "composite", "agility"):
        if key not in inventory["files"]:
            continue
        dest = targets[key]
        dest.parent.mkdir(parents=True, exist_ok=True)
        if key in ("clear", "composite", "agility"):
            case = GRAPH if key == "composite" else CLEAR
            backend = (inventory["graphBackends"][0] if case == GRAPH
                       else "d3d12" if key == "agility" else api)
            probe = request(cases, case, backend, MISSING, config)
            for label in ("missing", "changed"):
                if label == "changed":
                    dest.write_bytes(b"unrelated file")
                failure = launch(moved, probe, out / (key + "-" + label), "deployment")
                reason = "Missing or linked deployment" if label == "missing" else "Deployment digest mismatch"
                require(failure["error"] == f"{reason}: {key}", failure)
        shutil.copy(paths[key], dest)

    if "viewer" in inventory["files"]:
        # Use the same incomplete copy to reject a missing camera host, an altered scene
        # shader and a missing Detailed program before selecting any device.
        probe = request(cases, "viewer-courtyard", api, MISSING, config)
        for key in ["viewer"] + inventory["scene"] + inventory["detailed"]:
            dest = targets[key]
            dest.parent.mkdir(parents=True, exist_ok=True)
            if key in ("viewer", "Geometry", "ConsumeWork"):
                current = probe
                if key == "Geometry":
                    dest.write_bytes(b"wrong shader")
                if key == "ConsumeWork":
                    current = dict(probe, mode="diagnostic", overrides=dict(inspection="detailed"))
                failure = launch(moved, current, out / ("unavailable-" + key), "deployment")
                require(key in failure["error"], failure)
            shutil.copy(paths[key], dest)

    # A submission can survive a failed wait. Never turn the prefix into a completion.
    lines = ("ORIGO_READBACK device vulkan Develop 00000000-0000-0000-0000-000000000001 - test\n"
             "ORIGO_READBACK runtime loaderVersion 1.4\nORIGO_READBACK detail apiVersion 1.3\n"
             "ORIGO_REPLAY run 7 Develop\nORIGO_REPLAY binding none\nORIGO_REPLAY submitted 7 0 1\n")
    row = dict(submissions=[])
    replay.collect(lines, row, False)
    require(len(row["submissions"]) == 1 and not row["submissions"][0]["readback"], row)
    row["conditions"] = request(cases, CLEAR, "vulkan", row["actual"]["device"]["uuid"], "Develop")["conditions"]
    replay.verify_device(row, {})
    for key, value in (("adapter", MISSING), ("binding", "VulkanMutableV1"),
                       ("configuration", "Release"), ("backend", "d3d12")):
        try:
            replay.verify_device(dict(row, conditions=dict(row["conditions"], **{key: value})), {})
        except ValueError:
            continue
        raise AssertionError("Accepted wrong " + key)
    for suffix in ("ORIGO_REPLAY submitted 99 1 2", "ORIGO_READBACK frame 0 2",
                   "ORIGO_REPLAY run 7 Develop", "ORIGO_READBACK device vulkan Develop - - duplicate"):
        try:
            replay.collect(lines + suffix, dict(submissions=[]), False)
        except ValueError:
            continue
        raise AssertionError("Accepted " + suffix)
    print("Rejected unsupported, stale and missing inputs, deployments and crossed receipts")


def unique_selector(api, selected, devices):
    # The selected device must be addressable among all adapters, including rejected ones.
    for key in (("uuid", "luid") if api == "vulkan" else ("luid",)):
        value = selected.get(key)
        if value and sum(d.get(key) == value for d in devices) == 1:
            return value
    raise AssertionError("No unique selector for the probed adapter")


def discover(api, paths, graph, out):
    # Pick once for the test. The deployed runner itself never accepts an automatic selector.
    prefix = ([paths["graph"], paths["composite"]] if graph else
              [paths["clear"], "--capture-clears", "1", "0", "0", "1", "0", "1", "1", "1"])
    result = subprocess.run(prefix + ["--backend", api], cwd=out, stdout=subprocess.PIPE,
                            stderr=subprocess.STDOUT, timeout=60)
    if result.returncode == 77:
        print(result.stdout.decode(errors="replace"))
        return None
    require(result.returncode == 0, result.stdout)
    device, = [s for s in result.stdout.decode(errors="replace").splitlines()
               if s.startswith("ORIGO_READBACK device ")]
    _, _, _, _, uuid, luid, _ = device.split(" ", 6)
    selected = dict(uuid=None if uuid == "-" else uuid, luid=None if luid == "-" else "luid:" + luid)
    listing = invoke([paths["clear"], "--list-adapters", "--backend", api]).decode(errors="replace")
    devices = []
    for line in listing.splitlines():
        if line.startswith("Name: "):
            devices.append({})
        elif line.startswith("Device UUID: "):
            devices[-1]["uuid"] = line.split()[-1]
        elif line.startswith("Device LUID: "):
            devices[-1]["luid"] = "luid:" + line.split()[-1]
    return unique_selector(api, selected, devices)


def replay_targets(api, adapter, paths, graph, out):
    for case in ([CLEAR, GRAPH] if graph else [CLEAR]):
        selected = adapter if adapter is not None else discover(api, paths, case == GRAPH, out)
        if selected is None:
            print(api, case, "skipped: no eligible adapter")
            continue
        yield case, selected


def check_discovery(out):
    uuid = "00000000-0000-0000-0000-000000000001"
    luid = "luid:0100000000000000"
    first = dict(uuid=uuid, luid=luid)
    other = dict(uuid=uuid, luid="luid:0200000000000000", rejectionReasons=["no bindings"])
    require(unique_selector("vulkan", first, [first]) == uuid
            and unique_selector("vulkan", first, [first, other]) == luid,
            "Capability filtering hid a duplicate UUID")
    try:
        unique_selector("vulkan", first, [first, first])
    except AssertionError:
        pass
    else:
        raise AssertionError("Accepted duplicate UUID and LUID")

    paths = dict(clear="clear", graph="graph", composite="shader")
    listing = f"Name: A\nDevice UUID: {uuid}\nDevice LUID: {luid[5:]}\nName: B\nDevice UUID: {uuid}\n"
    device = f"ORIGO_READBACK device vulkan Develop {uuid} {luid[5:]} A\n"

    def probe(cmd, **kwargs):
        if cmd[0] == paths["graph"]:
            return subprocess.CompletedProcess(cmd, 77, b"No eligible graph adapter")
        text = listing if "--list-adapters" in cmd else device
        return subprocess.CompletedProcess(cmd, 0, text.encode())

    with patch.object(subprocess, "run", side_effect=probe) as run:
        require(list(replay_targets("vulkan", None, paths, True, out)) == [(CLEAR, luid)],
                "A skipped graph suppressed clear coverage")
        run.reset_mock()
        require(list(replay_targets("vulkan", uuid, paths, True, out)) == [(CLEAR, uuid), (GRAPH, uuid)],
                "Changed an explicit selector")
        run.assert_not_called()


def late_failure(args, paths, out):
    # Occupy the final export between the runner's directory claim and the real native launch.
    original = subprocess.run

    def conflict(cmd, **kwargs):
        if cmd[0] == paths["graph"]:
            target = out / "exports/clear-settled"
            target.mkdir()
            (target / "manifest.json").write_bytes(b"occupied")
        return original(cmd, **kwargs)

    request = argparse.Namespace(recipe=out.parent / (GRAPH + ".json"), input=source(GRAPH),
                                 output=out, environment=None, strict_validation=args.strict_validation)
    with patch.object(subprocess, "run", conflict):
        report = replay.run(request, args.bundle)
    require(report == json.loads((out / "replay.json").read_bytes()) and report["status"] == "failed"
            and report["stage"] == "host" and report["hostExitCode"] == 1 and report["error"]
            and (out / "exports/clear-settled/manifest.json").read_bytes() == b"occupied"
            and (out / "exports/clear-pending/manifest.json").is_file()
            and len(report["submissions"]) == 3 and not report["packages"]
            and all(r["id"]["run"] == report["run"]["id"] for r in report["submissions"]), report)
    return report["run"]["id"]


def hardware(args, out, cases, inventory, paths):
    api = args.backend
    graph = api in inventory["graphBackends"]
    config = inventory["configuration"]
    runs = set()
    failed_runs = set()
    for name, adapter in replay_targets(api, args.adapter, paths, graph, out):
        print(api, name, adapter)
        recipe = request(cases, name, api, adapter, config)
        env = out / (name + "-environment.json")
        replay.save(env, dict(schema="origo.replay-environment/1", conditions=recipe["conditions"],
                              capabilities=cases[name]["capabilities"], dependencies=recipe["dependencies"]))
        for suffix in ("", "-repeat", "-variant"):
            current = recipe
            if suffix == "-variant":
                old = "Release" if config != "Release" else "Debug"
                current = dict(recipe, mode="variant", overrides=dict(configuration=config),
                               conditions=dict(recipe["conditions"], configuration=old))
            dest = out / (name + suffix)
            row = launch(args.bundle, current, dest, strict=args.strict_validation, env=env)
            run = row["run"]["id"]
            require(run not in runs | failed_runs and row["run"]["scope"] == "native" and
                    row["mode"] == current["mode"] and row["conditions"] == recipe["conditions"]
                    and row["hostExitCode"] == 0 and row["actual"]["configuration"] == config
                    and row["actual"]["binding"] == recipe["conditions"]["binding"]
                    and row["actual"]["device"]["backendKind"] == api
                    and row["log"]["sha256"] == replay.digest(dest / row["log"]["path"])
                    and all(f["sha256"] == f["actualSha256"] for f in row["deployment"].values()), row)
            if args.strict_validation:
                require(row["validation"]["status"] == "passed", row)
            runs.add(run)
            if name == CLEAR:
                package, = row["packages"]
                require(package["run"] == dict(scope="import", id=replay.digest(dest / "source/manifest.json"))
                        and package["profile"] == "offscreen-clear/1"
                        and [s["step"] for s in row["submissions"]] == ["red", "cyan"]
                        and all(s["readback"] and s["run"] == run for s in row["submissions"]), row)
            else:
                require([s["role"] for s in row["submissions"]] == ["primary", "output", "primary"]
                        and row["outputs"] == dict(quadrants="submitted", clear="not-requested")
                        and len(row["packages"]) == 4 and all(p["run"] == row["run"] for p in row["packages"]),
                        row)
            if not suffix:
                baseline = {p: replay.digest(p) for p in dest.rglob("*") if p.is_file()}
                invoke([sys.executable, "-I", "-S", args.bundle, dest / "recipe.json", dest / "input.json",
                        "--output", dest], 1)

        pair = compare(paths["tool"], out / name, out / (name + "-repeat"), out / (name + "-pair"), 0)
        require(pair["status"] == "equivalent" and pair["left"]["run"] != pair["right"]["run"], name)
        check_replay_conflicts(paths["tool"], out / name, out / (name + "-repeat"), out / (name + "-conflicts"))
        if name == GRAPH:
            require(pair["questions"]["graph"]["topology"] ==
                    [["quadrants", "primary"], ["quadrants", "output"], ["clear", "primary"]], name)
            broken = out / "wrong-output"
            shutil.copytree(out / (name + "-repeat"), broken)
            result = json.loads((broken / "replay.json").read_bytes())
            result["outputs"]["clear"] = "submitted"
            (broken / "replay.json").write_text(json.dumps(result))
            wrong = compare(paths["tool"], out / name, broken, out / "output-conflict", 1)
            require(wrong["right"]["review"] == "invalid", name)
        else:
            for image in pair["questions"]["image"]["images"].values():
                require(image["maxDelta"] == 0 and image["region"] == [0, 0, 7, 5], name)
        absent = request(cases, name, api, MISSING, config)
        failed = launch(args.bundle, absent, out / (name + "-absent"), "host", args.strict_validation)
        require(failed["run"]["id"] not in runs | failed_runs and "actual" not in failed
                and failed["hostConfiguration"] == config and failed["hostExitCode"] != 0 and not failed["submissions"]
                and not failed["packages"] and "log" in failed, failed)
        failure = compare(paths["tool"], out / name, out / (name + "-absent"), out / (name + "-failure"), 6)
        require(failure["status"] == "execution-failed", name)
        failed_runs.add(failed["run"]["id"])
        if name == GRAPH:
            late = late_failure(args, paths, out / "late-failure")
            require(late not in runs | failed_runs, "Reused native identity after export failure")
        require(all(replay.digest(p) == value for p, value in baseline.items()), "Previous evidence changed")
    if not runs:
        sys.exit(77)
    print(api, len(runs), "new successful Runs, checked rejection and retained receipts")


def check(args, out):
    with zipfile.ZipFile(args.bundle) as bundle:
        inventory = json.loads(bundle.read("deployment.json"))
    paths = {key: args.bundle.parent / item["path"] for key, item in inventory["files"].items()}
    registry = json.loads(invoke([paths["tool"], "list-cases"]))
    cases = {case["template"]["case"]: case for case in registry["cases"]}
    if args.contracts:
        contracts(args, out, cases, inventory, paths)
    else:
        hardware(args, out, cases, inventory, paths)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("bundle", type=Path)
    mode = parser.add_mutually_exclusive_group(required=True)
    mode.add_argument("--contracts", action="store_true")
    mode.add_argument("--backend", choices=("vulkan", "d3d12"))
    parser.add_argument("--adapter")
    parser.add_argument("--strict-validation", action="store_true")
    parser.add_argument("--output", type=Path)
    options = parser.parse_args()
    options.bundle = options.bundle.resolve()
    if options.output:
        options.output.mkdir(parents=True)
        check(options, options.output.resolve())
    else:
        with tempfile.TemporaryDirectory() as directory:
            check(options, Path(directory).resolve())
