"""Exercise explicit selection sharing and investigation reports in a real Viewer."""

import argparse
import asyncio
import copy
import hashlib
import json
from pathlib import Path
import subprocess
import sys

from check_investigation import business, verify_export
from check_live import cli
from run_window_check import Driver, verify_interactive_work, verify_submission_evidence
from viewer_test_support import (
    require, validation_environment, validation_evidence, verify_device, verify_work,
)


CLIENT = Path(__file__).resolve().parents[3] / "tools/capture/live.py"


def reader(args, directory, *options, reject=False):
    proc = subprocess.run([sys.executable, "-I", "-B", "-S", args.reader, directory, *options],
                          capture_output=True, timeout=10)
    require(proc.returncode == int(reject), (directory, options, proc.returncode, proc.stderr))
    if reject:
        require(b"Rejected package (investigation)" in proc.stderr, proc.stderr)
    else:
        return json.loads(proc.stdout)


def write(path, value):
    path.write_text(json.dumps(value, indent=2) + "\n", encoding="utf8")


async def return_report(adapter, endpoint, folder, package, reference, number):
    import mcp

    command = ["-I", "-B", str(adapter), "--snapshot", str(package), "--selection", str(reference),
               "--reports", str(folder)]
    if endpoint:
        command.append("--live")
    params = mcp.StdioServerParameters(command=sys.executable, args=command)
    async with mcp.Client(params, read_timeout_seconds=10) as client:
        trace = dict(protocol=client.protocol_version, tools=[t.name for t in (await client.list_tools()).tools])

        async def call(name, **kwargs):
            result = await client.call_tool(name, kwargs)
            value = result.structured_content
            require(not result.is_error and value["status"] == "ok" and
                    json.loads(result.content[0].text) == value, (name, result))
            trace[name] = value
            return value

        if endpoint:
            listing = await call("list_sessions")
            require(any(s["endpoint"] == endpoint for s in listing["sessions"]), "missing Viewer endpoint")
            shared = await call("shared_selection", endpoint=endpoint)
            latest = cli(CLIENT, "latest", endpoint)["evidence"]
            row = (await call("show_submission", endpoint=endpoint, operation=str(latest["operation"]),
                              submission=str(latest["primary"]["submission"])))["evidence"]
            require(row["sequence"] == str(latest["sequence"]) and row["run"] == str(latest["run"])
                    and row["sequence"] != shared["selection"]["publication"]["sequence"],
                    "wrong independent MCP submission")
        opened = await call("open_snapshot")
        require(opened["execution"] == json.loads((package / "execution.json").read_bytes()) and
                (not endpoint or opened["selection"] == shared["selection"]), "MCP changed the snapshot")
        result = await call("write_report", handle=opened["handle"], author="Viewer check",
                            ruleVersion="coverage/1", finding="The snapshot identifies the output producer.",
                            limits="No pixel comparison.", nextExperiment="Compare a new execution.")
        require(result["investigation"]["source"] == opened["source"], "report changed MCP source")
        write(folder / f"mcp-{number}.json", trace)
        return result


def investigate(args, driver, folder):
    def panel(start, **values):
        return driver.wait(f"investigation {values}", lambda: driver.event(
            "investigation", start, lambda row: all(row[k] == v for k, v in values.items())), timeout=3)

    def at(sequence):
        driver.wait(f"scene {sequence}", lambda: driver.event(
            "window-publication", match=lambda row: row["sequence"] == sequence), timeout=24)

    def lookup(sequence):
        driver.click("Scene lookup")
        driver.window.type_number(sequence)
        driver.wait_frames(len(driver.records), "numeric input")
        return panel(driver.click("By sequence"), sequence=sequence, available=True)

    def share(original, number):
        seq = original["sequence"]
        panel(driver.click("Hold"), held=seq)
        panel(driver.click("Freeze"), frozen=seq)
        panel(driver.click("Share selection"), sharedSequence=seq, shareRevision=number)
        start = driver.click("Export frozen")
        event = driver.wait("frozen export", lambda: driver.event(
            "investigation-export", start, lambda row: row["sequence"] == seq))
        return folder / event["path"]

    def report(original, package, number):
        suffix = f"{original['run']}-{number}"
        saved = folder / f"origo-selection-{suffix}/selection.json"
        panel(driver.click("Save ref"), message="Saved ./" + saved.relative_to(folder).as_posix())
        ref = json.loads(saved.read_bytes())
        reference = saved
        if endpoint:
            shared = cli(CLIENT, "shared", endpoint)
            reply = folder / f"reply-{number}.json"
            write(reply, shared)
            require(shared["selection"] == ref, "different online and saved selections")
            if number == 1:
                require(shared["coverage"] == "expired", "wrong online coverage after eviction")
                reference = reply
        require(ref["revision"] == str(number) and
                ref["publication"]["sequence"] == str(original["sequence"]) and
                all(ref["primary"][key] == str(original[key]) for key in
                    ("run", "operation", "submission", "point")), "different shared selections")
        if number == 1:
            require(ref["focus"] == "output", "shared graph followed the private selection")
        else:
            section = json.loads((package / "execution.json").read_bytes())["scene"]["section"]["binding"]
            require(ref["section"] == {k: section[k] for k in ("instance", "geometry", "section")},
                    "wrong shared instance or section")
        options = ("--author", "Viewer check", "--rule-version", "coverage/1",
                   "--finding", "The snapshot identifies the output producer.",
                   "--limits", "No pixel comparison.", "--next-experiment", "Compare a new execution.")
        target = folder / ("origo-report-" + suffix)
        invalid = copy.deepcopy(ref)
        if number == 2:
            invalid["section"]["instance"]["generation"] += 1
        else:
            invalid["primary"]["run"] = "0"
        bad = folder / f"wrong-{number}.json"
        write(bad, invalid)
        reader(args, package, "--write-report", folder, "--selection", bad, *options, reject=True)
        reader(args, package, "--write-report", package, "--selection", reference, *options, reject=True)
        require(not target.exists(), "failed report published")
        command = ("--write-report", folder, "--selection", reference, *options)
        if args.mcp:
            result = asyncio.run(return_report(args.mcp, endpoint, folder, package, reference, number))
        else:
            result = reader(args, package, *command)
        reader(args, package, *command, reject=True)
        source = result["investigation"]["source"]
        require(result["reportDirectory"] == target.name and
                source["manifestSha256"] == hashlib.sha256((package / "manifest.json").read_bytes()).hexdigest()
                and result["investigation"]["selection"] == ref, "report changed selection or digest")
        return target, saved, int(source["cutoff"])

    at(15)
    registration = driver.event("live-capture")
    require(bool(registration) != args.file_only, "unexpected endpoint state")
    endpoint = registration and registration["endpoint"]
    if endpoint:
        cli(CLIENT, "shared", endpoint, code=5)
    panel(driver.click("Investigate", separate_edges=True), available=True)
    at(436)
    first = lookup(436)
    panel(driver.click("Output graph"), sequence=436, output=True)
    package = share(first, 1)
    at(480)
    later = lookup(480)
    at(505)
    if endpoint:
        remote = cli(CLIENT, "latest", endpoint)["evidence"]
        require(remote["sequence"] > 480, "agent did not select another publication")
    root, saved, cutoff = report(first, package, 1)
    panel(len(driver.records), sequence=480, sharedSequence=436, reportCutoff=0)

    def refused(path, mutate, reason):
        original = path.read_bytes()
        path.write_bytes(mutate(original))
        reader(args, root, "--open-report", "--selection", saved, reject=True)
        start = driver.click("Open report")
        driver.wait("refused handoff", lambda: driver.event("investigation", start, lambda row:
                    row["message"].startswith("Handoff failed. " + reason) and row["sequence"] == 480
                    and row["submission"] == later["submission"] and not row["reportCutoff"]))
        path.write_bytes(original)

    def wrong_revision(data):
        doc = json.loads(data)
        doc["selection"]["revision"] = "2"
        return json.dumps(doc).encode()

    # Whitespace preserves manifest semantics while changing its exact byte identity.
    refused(root / "evidence/manifest.json", lambda original: original + b" ", "Report evidence")
    refused(root / "report.json", wrong_revision, "Report does not match")
    panel(driver.click("Open report"), sequence=436, output=True, available=True,
          submission=first["submission"], reportCutoff=cutoff)
    panel(driver.click("Release"), available=False, held=0)
    panel(driver.click("Latest"), available=True, reportCutoff=0)
    panel(driver.click("Open report"), sequence=436, available=False, reportCutoff=cutoff)
    panel(driver.click("Unshare"), shareRevision=0, reportCutoff=0)
    if endpoint:
        cli(CLIENT, "shared", endpoint, code=5)

    request = driver.click("Next Detailed")
    job = driver.wait("one-shot settlement", lambda: driver.event("work-once", request))
    require(job["complete"] and job["released"], "incomplete Detailed job")
    detail = panel(driver.click("Open Work"), submission=job["submission"], available=True)
    second = share(detail, 2)
    panel(driver.click("Latest"), available=True, shareRevision=2)
    other, ref, cutoff = report(detail, second, 2)
    reader(args, other, "--open-report", "--selection", saved, reject=True)
    # The second report points to the standing ring. Change the editor selection
    # after sharing and verify navigation never steals it or requests another Probe.
    driver.click("Investigate")
    start = driver.click("Amber block")
    probe = driver.wait("Amber Probe", lambda: driver.event(
        "window-probe", start, lambda row: row["key"] == "amber-block"))
    amber = driver.event("window-publication", start, lambda row: row["sequence"] == probe["sequence"])
    require(amber["selectedInstance"]["slot"] != json.loads(ref.read_bytes())["section"]["instance"]["slot"],
            "test needs a different edit target")
    panel(driver.click("Investigate"), shareRevision=2)
    start = len(driver.records)
    panel(driver.click("Open report"), submission=job["submission"], available=True,
          reportCutoff=cutoff, sequence=detail["sequence"], output=False)
    driver.wait_frames(len(driver.records), "post-report publications")
    pubs = [r for r in driver.records[start:] if r["event"] == "window-publication"]
    require(pubs and not driver.event("window-probe", start) and all(
        r[k] == amber[k] for r in pubs for k in ("selectedInstance", "revision", "worldToView",
                                                "animationPlaying", "animationPhaseSeconds")),
        "report navigation disturbed editing or simulation")
    return detail["sequence"], [(root, saved), (other, ref)]


def run(args, active):
    folder = args.output / ("handoff" if active else "control")
    folder.mkdir(parents=True)
    command = [str(args.viewer.resolve()), "--backend", args.backend, "--adapter", args.adapter,
               "--window-diagnostics", "--capture-submissions", "--geometry-work", "auto",
               "--capture-work-ready", "--animation-time", "0", "--window-fps", "60", "--vsync", "on"]
    if not args.file_only:
        command.append("--capture-live")
    if args.profile:
        command.extend(("--profile-window", "graph"))
    log = folder / "native.log"
    detailed = None
    reports = []
    with log.open("wb") as sink, log.open("rb") as stream:
        child = subprocess.Popen(command, cwd=folder, stdout=sink, stderr=subprocess.STDOUT,
                                 env=validation_environment(args.backend, True))
        try:
            driver = Driver(child, stream, False)
            driver.wait("Viewer window", driver.window.find)
            if active:
                detailed, reports = investigate(args, driver, folder)
            else:
                driver.wait("control prefix", lambda: driver.event("window-output",
                            match=lambda r: r["sceneSubmissionSequence"] >= 505), timeout=24)
            driver.finish()
        finally:
            if child.poll() is None:
                child.kill()
                child.wait()
    verify_device(driver.event("device"), args.backend, args.adapter)
    verify_submission_evidence(driver.records)
    verify_interactive_work(driver.records, verify_work(driver.records, "auto", detailed_sequence=detailed))
    require(any(r["event"] == "window-profile" for r in driver.records) == args.profile, "Profiler mismatch")
    validation = validation_evidence(log.read_text(encoding="utf8", errors="replace"), args.backend, True)
    write(folder / "manifest.json", dict(command=command, validation=validation, detailed=detailed))
    exports = [r for r in driver.records if r["event"] == "investigation-export"]
    require([r["sequence"] for r in exports] == ([436, detailed] if active else []), "unexpected exports")
    for number, ((root, ref), event) in enumerate(zip(reports, exports), 1):
        moved = args.output / f"moved-{number}"
        root.rename(moved)
        evidence = moved / "evidence"
        verify_export(driver.records, evidence, event)
        proc = subprocess.run([args.inspector, "inspect", evidence], capture_output=True, check=True, timeout=10)
        (folder / f"inspect-{number}.log").write_bytes(proc.stdout)
        result = reader(args, moved, "--open-report", "--selection", ref)
        require(result["packageId"].encode() in proc.stdout, "native reader returned another package")
        if number == 2:
            require(result["sceneReview"]["consumption"] == "verified", "unverified Detailed consumption")
        require(result["execution"] == json.loads((folder / event["path"] / "execution.json").read_bytes()),
                "relocated report differs from original")
        write(folder / f"read-{number}.json", result)
    return business(driver.records)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("viewer", type=Path)
    parser.add_argument("inspector", type=Path)
    parser.add_argument("reader", type=Path)
    parser.add_argument("--backend", choices=("vulkan", "d3d12"), required=True)
    parser.add_argument("--adapter", required=True)
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--profile", action="store_true")
    parser.add_argument("--mcp", type=Path, help="return reports through this MCP adapter using the SDK")
    parser.add_argument("--file-only", action="store_true", help="check handoff without any live endpoint")
    args = parser.parse_args()
    require(run(args, True) == run(args, False), "handoff changed the first 500 business steps")
    print("Verified shared 436/480, expired and held navigation, Detailed, two moved reports and 500 paired steps")
