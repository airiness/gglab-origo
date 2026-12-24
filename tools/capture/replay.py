"""Check a fixed recipe, run a pinned offscreen host and preserve the independent receipts."""

import argparse
import hashlib
import json
from pathlib import Path
import subprocess
import sys
from types import SimpleNamespace
import zipfile

from graph_receipts import submissions, verify_graphs
from src.rhi.tests import offscreen_recipe as clear
from src.rhi.tests import readback
from tools.d3d12_diagnostics import d3d12_evidence
from tools.rhi_diagnostics import check_teardown
from tools.vulkan_layers import check_diagnostics

MAX_METADATA = 256 * 1024
HOST_TIMEOUT = 60
READER_TIMEOUT = 30


def require(condition, message):
    if not condition:
        raise ValueError(message)


def digest(path):
    with path.open("rb") as stream:
        hasher = hashlib.sha256()
        for chunk in iter(lambda: stream.read(1024 * 1024), b""):
            hasher.update(chunk)
    return hasher.hexdigest()


def save(path, data):
    with path.open("x", encoding="utf-8", newline="\n") as stream:
        json.dump(data, stream, indent=2, allow_nan=False)
        stream.write("\n")


def freeze(source, target):
    require(not source.is_symlink() and source.is_file() and source.stat().st_nlink == 1,
            f"Missing or linked {target.name}")
    with source.open("rb") as stream:
        raw = stream.read(MAX_METADATA + 1)
    require(0 < len(raw) <= MAX_METADATA, f"Invalid size for {target.name}")
    with target.open("xb") as stream:
        stream.write(raw)


def deployed(root, inventory, report, key):
    item = inventory["files"].get(key)
    require(item is not None, f"Missing deployment entry: {key}")
    path = root / item["path"]
    require(path.is_file() and not path.is_symlink(), f"Missing or linked deployment: {key}")
    actual = digest(path)
    report["deployment"][key] = dict(item, actualSha256=actual)
    require(actual == item["sha256"], f"Deployment digest mismatch: {key}")
    return path


def check_request(args, tool, report):
    out = args.output
    cmd = [tool, "check-recipe"]
    for name, source in (("recipe", args.recipe), ("input", args.input), ("environment", args.environment)):
        if source is not None:
            target = out / (name + ".json")
            freeze(source, target)
            if name == "environment":
                cmd.append("--environment")
            cmd.append(target)
    result = subprocess.run(cmd, capture_output=True, timeout=READER_TIMEOUT)
    require(result.returncode in (0, 1) and result.stdout, "Recipe checker did not return a verdict")
    check = json.loads(result.stdout)
    save(out / "check.json", check)
    report["checkSha256"] = digest(out / "check.json")
    require(check["schema"] == "origo.replay-check/1" and check["execution"] == "not-started",
            "Unexpected preflight report")
    if result.returncode or check["status"] != "valid":
        raise ValueError(f"{check['code']}: {check['field']}")
    recipe = check["recipe"]
    report.update(case=recipe["case"], caseVersion=recipe["caseVersion"], mode=recipe["mode"],
                  recipeSha256=check["recipeSha256"], inputSha256=recipe["inputSha256"],
                  conditions=check["plan"]["conditions"])
    require(report["recipeSha256"] == digest(out / "recipe.json") and
            report["inputSha256"] == digest(out / "input.json"), "Checked inputs changed")
    return check


def select_host(inventory, report, plan):
    case = report["case"]
    require(case in ("offscreen-clear", "independent-graph", "viewer-courtyard", "viewer-measurement")
            and report["caseVersion"] == 1,
            "No registered replay host for this case")
    graph = case == "independent-graph"
    deps = ["graph", "composite"] if graph else ["clear"]
    if case.startswith("viewer-"):
        require("viewer" in inventory["files"], "Viewer not deployed")
        require(case != "viewer-measurement" or inventory["measurement"], "Viewer profiling unavailable")
        deps = ["viewer"] + inventory["scene"]
        if plan["observations"]["inspection"] == "detailed":
            deps.extend(inventory["detailed"])
    conditions = report["conditions"]
    backend = conditions["backend"]
    require(inventory["configuration"] == conditions["configuration"], "Wrong build configuration")
    require(backend in inventory["graphBackends" if graph else "backends"], "Backend not deployed")
    if backend == "d3d12":
        deps.append("agility")
        if report["strictValidation"]:
            deps.append("debugLayer")
    if graph:
        report["profiled"] = inventory["profiled"]
    return deps


def command(cmd, output, log):
    with (output / log).open("xb") as sink:
        result = subprocess.run(cmd, cwd=output, stdout=sink, stderr=subprocess.STDOUT,
                                timeout=READER_TIMEOUT)
    require(result.returncode == 0, f"Command exited {result.returncode}, see {log}")


def inspect(package, out, paths, report):
    name = package.name
    command([paths["tool"], "inspect", package], out, name + ".inspect.log")
    cmd = [sys.executable, "-B", "-I", "-S", paths["reader"], package]
    if report["case"] == "offscreen-clear" and report["strictValidation"]:
        cmd.append("--strict-validation")
    command(cmd, out, name + ".verified.json")
    result = json.loads((out / (name + ".verified.json")).read_bytes())
    # The original clear reader returns the pixel verdict without repeating the profile.
    result["profile"] = json.loads((package / "manifest.json").read_bytes())["profile"]
    report["packages"].append(dict(path=package.relative_to(out).as_posix(),
                                   manifestSha256=digest(package / "manifest.json"),
                                   packageId=result["packageId"], profile=result["profile"],
                                   run=result["run"], cutoff=result["cutoff"]))
    return result


def collect(text, report, graph):
    # Preserve even a partial prefix before deciding whether this run qualifies.
    runs = [line.split() for line in text.splitlines() if line.startswith("ORIGO_REPLAY run ")]
    if not runs:
        return
    require(len(runs) == 1 and len(runs[0]) == 4, "Missing or ambiguous native identity")
    _, _, run, configuration = runs[0]
    require(run.isascii() and run.isdigit() and 0 < int(run) < 2**64, "Invalid native Run")
    report["run"] = {"scope": "native", "id": run}
    report["hostConfiguration"] = configuration
    records = [s[len(readback.PREFIX):] for s in text.splitlines() if s.startswith(readback.PREFIX)]
    rows = report["submissions"]
    if graph:
        rows.extend(submissions(text, run))
    else:
        for line in text.splitlines():
            if line.startswith("ORIGO_REPLAY submitted "):
                _, _, owner, index, point = line.split()
                require(owner == run and index == str(len(rows)) and len(rows) < 2 and
                        point.isdigit() and 0 < int(point) < 2**64, "Invalid clear submission")
                rows.append(dict(step=("red", "cyan")[len(rows)], queue="graphics",
                                 run=run, point=point, readback=False))
            elif line.startswith("ORIGO_READBACK frame "):
                _, _, index, point, *_ = line.split()
                require(rows and index == str(len(rows) - 1) and point == rows[-1]["point"]
                        and not rows[-1]["readback"], "Unmatched clear completion")
                rows[-1]["readback"] = True

    bindings = [s.split() for s in text.splitlines() if s.startswith("ORIGO_REPLAY binding ")]
    if records and records[0].startswith("device "):
        device, build, remaining = readback.parse_device(records, "graph" if graph else "manual")
        require(build == configuration and len(bindings) == 1 and len(bindings[0]) == 3
                and (not remaining if graph else all(s.startswith("frame ") for s in remaining)),
                "Missing or ambiguous native device")
        report["actual"] = dict(device=device, configuration=build, binding=bindings[0][2])


def verify_device(report, paths):
    require(report["run"] and "actual" in report, "Missing native Run or device")
    actual, expected = report["actual"], report["conditions"]
    device = actual["device"]
    require(device["backendKind"] == expected["backend"] and
            actual["configuration"] == expected["configuration"] and
            actual["binding"] == expected["binding"], "Native execution conditions differ")
    clear.check_adapter(device, expected["adapter"])
    runtime = device["instanceBackend"]
    if expected["backend"] == "d3d12":
        require(runtime["requestedSdkVersion"] == runtime["sdkVersion"] and
                paths["agility"].samefile(runtime["corePath"]), "Unexpected loaded Agility SDK")
    else:
        require(runtime.get("loaderVersion") and device["backend"].get("apiVersion"),
                "Missing Vulkan runtime details")


def native_host(out, paths, report, plan, viewer):
    api = report["conditions"]["backend"]
    strict = report["strictValidation"]
    settings, env = readback.environment(api, strict)
    report["validationSettings"] = settings
    if viewer:
        import viewer_receipts
        cmd = [paths["viewer"], *viewer_receipts.arguments(plan)]
        if report["case"] == "viewer-measurement" and not strict:
            from viewer_test_support import measurement_environment
            env = measurement_environment()
            report["validationSettings"] = {"VK_LOADER_LAYERS_DISABLE": "~all~", "ORIGO_D3D12_DEBUG_LAYER": "0"}
    else:
        (out / "exports").mkdir()
        cmd = [paths["graph"], paths["composite"], "--snapshots", "exports"]
    cmd += ["--backend", api, "--adapter", report["conditions"]["adapter"]]
    log = out / "native.log"
    with log.open("xb") as sink:
        result = subprocess.run(cmd, env=env, cwd=out, stdout=sink, stderr=subprocess.STDOUT,
                                timeout=HOST_TIMEOUT)
    report["hostExitCode"] = result.returncode
    text = log.read_text(encoding="utf-8", errors="replace")
    if result.returncode:
        detail = next((s for s in reversed(text.splitlines()) if s.strip()
                       and not s.startswith(("ORIGO_", "[Vulkan Loader]", "Graph receipt "))), "")
        raise ValueError(f"Host exited {result.returncode}: {detail}, see native.log")
    check_teardown(text)
    if strict:
        evidence = (d3d12_evidence(text, allowed_warnings=()) if api == "d3d12"
                    else clear.validation_evidence(api, text))
        report["validation"] = evidence
        require(evidence["status"] == "passed", evidence.get("error", "Validation failed"))
    else:
        report["validation"] = clear.NO_VALIDATION
        if api == "vulkan":
            check_diagnostics(text)


def clear_host(out, paths, report):
    args = SimpleNamespace(exe=paths["clear"], recipe=out / "input.json", output=out / "source",
                           backend=report["conditions"]["backend"], adapter=report["conditions"]["adapter"],
                           strict_validation=report["strictValidation"], row_alignment=1, ctest=False)
    try:
        receipt = readback.capture(args, expected_sha256=report["inputSha256"])
    finally:
        source = args.output / "manifest.json"
        if source.is_file():
            raw = json.loads(source.read_bytes())
            report["hostExitCode"] = raw.get("readbackExitCode")
            report["validation"] = raw.get("validation")
    require(receipt["build"]["sha256"] == report["deployment"]["clear"]["sha256"] and
            receipt["recipe"]["sha256"] == report["inputSha256"], "Clear host or input changed")
    clear.verify(args.output, args.recipe, execution="manual", strict=args.strict_validation)
    return receipt


def verify_clear(receipt, out, paths, report):
    rows = report["submissions"]
    require(len(rows) == 2 and all(row["readback"] for row in rows)
            and [(row["step"], row["point"]) for row in rows]
            == [(f["id"], str(f["completion"]["value"])) for f in receipt["frames"]]
            and receipt["device"] == report["actual"]["device"], "Wrong clear submission or completion")
    source = out / "source"
    command([paths["tool"], "pack-clear", source, out / "input.json", out / "package"], out, "pack.log")
    result = inspect(out / "package", out, paths, report)
    require(result["profile"] == "offscreen-clear/1" and result["pixelsPassed"]
            and result["cutoff"] == rows[-1]["point"]
            and result["run"] == dict(scope="import", id=digest(source / "manifest.json"))
            and digest(out / "package/native.log") == report["log"]["sha256"],
            "Wrong clear import or cutoff")


def verify_viewer(out, paths, report, plan, records):
    import viewer_receipts
    require(records[-1] == {"event": "complete", "status": "passed"}, "Missing Viewer shutdown")
    published = viewer_receipts.progress(records, report, plan)
    if report["case"] == "viewer-measurement":
        exports = viewer_receipts.measurement(out, records, report, plan, published)
    else:
        exports = viewer_receipts.courtyard(out, records, report, plan, published)
        report["image"] = dict(path="color.ppm", sha256=digest(out / "color.ppm"))
    for kind, source, cutoff in exports:
        name = "measurement" if kind == "measurement" else "detailed-" + source.stem
        package = out / name
        command([paths["tool"], "pack-" + kind, source, package], out, name + ".pack.log")
        result = inspect(package, out, paths, report)
        expected = report["run"] if kind == "measurement" else dict(scope="import", id=digest(source))
        require(result["success"] and result["run"] == expected and result["cutoff"] == cutoff,
                "Wrong Viewer package source, outcome or cutoff")
        if kind == "measurement":
            require(digest(source) == digest(package / "measurement.json"),
                    "Frozen measurement differs from archived report")
            report["progress"]["memberSetSha256"] = result["memberSetSha256"]


def execute(args, root, inventory, report):
    out = args.output
    report["stage"] = "deployment"
    tool = deployed(root, inventory, report, "tool")
    report["stage"] = "recipe"
    check = check_request(args, tool, report)
    report["stage"] = "requirements"
    plan = check["plan"]
    deps = select_host(inventory, report, plan)
    viewer = report["case"].startswith("viewer-")
    graph = report["case"] == "independent-graph"
    report["stage"] = "deployment"
    paths = dict(tool=tool)
    for key in ["reader"] + deps:
        paths[key] = deployed(root, inventory, report, key)

    log = (out / "native.log" if graph or viewer else
           out / "source" / clear.LOGS[report["conditions"]["backend"]])
    report["stage"] = "host"
    try:
        if graph or viewer:
            native_host(out, paths, report, plan, viewer)
        else:
            receipt = clear_host(out, paths, report)
    finally:
        if log.is_file():
            report["log"] = dict(path=log.relative_to(out).as_posix(), sha256=digest(log))
            text = log.read_text(encoding="utf-8", errors="replace")
            if viewer:
                import viewer_receipts
                records = viewer_receipts.collect(text, report)
            else:
                collect(text, report, graph)

    report["stage"] = "device"
    verify_device(report, paths)
    report["stage"] = "evidence"
    if viewer:
        verify_viewer(out, paths, report, plan, records)
        report["cutoff"] = dict(check["recipe"]["cutoff"], sequence=report["progress"]["lastSequence"])
    elif graph:
        def read(name):
            result = inspect(out / "exports" / name, out, paths, report)
            require(result["run"] == report["run"], "Wrong native snapshot Run")
            return result

        verify_graphs(report["submissions"], read, report["profiled"])
        report["outputs"] = {"quadrants": "submitted", "clear": "not-requested"}
    else:
        verify_clear(receipt, out, paths, report)

    report["stage"] = "integrity"
    for key in paths:
        deployed(root, inventory, report, key)
    for name in ("recipe", "input", "check", "environment"):
        expected = check.get("environmentSha256") if name == "environment" else report[name + "Sha256"]
        if expected:
            require(expected == digest(out / (name + ".json")), f"Changed {name}")
    require(report["log"]["sha256"] == digest(log), "Changed native log")
    report.update(stage="complete", status="passed")


def run(args, bundle):
    require(not args.output.is_symlink(), "Linked output directory")
    out = args.output.resolve()
    args.output = out
    for parent in out.parents:
        require(not any((parent / name).exists() for name in ("manifest.json", "replay.json")),
                "Output inside an existing package or replay")
    out.mkdir(parents=True, exist_ok=False)
    report = dict(schema="origo.replay-result/1", status="running", stage="inventory",
                  strictValidation=args.strict_validation, run=None, submissions=[], packages=[], deployment={})
    save(out / "replay.json", report)
    try:
        with zipfile.ZipFile(bundle) as archive:
            inventory = json.loads(archive.read("deployment.json"))
        execute(args, bundle.parent, inventory, report)
    except (*readback.ERRORS, IndexError, zipfile.BadZipFile, subprocess.SubprocessError) as error:
        report.update(status="failed", error=str(error))
    pending = out / "replay.pending"
    save(pending, report)
    pending.replace(out / "replay.json")
    return report


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("recipe", type=Path)
    parser.add_argument("input", type=Path)
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--environment", type=Path)
    parser.add_argument("--strict-validation", action="store_true")
    args = parser.parse_args()
    try:
        report = run(args, Path(sys.argv[0]).resolve())
    except (OSError, ValueError) as error:
        print(error, file=sys.stderr)
        return 1
    print(json.dumps(report))
    return int(report["status"] != "passed")


if __name__ == "__main__":
    sys.exit(main())
