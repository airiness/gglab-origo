"""Join saved Viewer evidence. No device, session discovery or live connection."""

import argparse
from bisect import bisect_left
import copy
import json
from pathlib import Path, PureWindowsPath
import re
import subprocess
import sys
import tempfile

from scene_consumption import MAPS, check_device, check_drawing, check_work_slots, records, single, verify_run
from viewer_receipts import collect, progress
from viewer_test_support import require, validation_evidence, verify_conditions, verify_work
import live


def same(actual, expected, field):
    # Preserve the distinction between numeric identities, strings and booleans.
    require(json.dumps(actual, sort_keys=True, allow_nan=False) ==
            json.dumps(expected, sort_keys=True, allow_nan=False), "mismatch in " + field)


def join_attempts(frames, attempts):
    require(len(frames) == len(attempts), "missing publication")
    for frame, attempt in zip(frames, attempts):
        for name in ("scene", "revision", "sequence", "point", "color"):
            same(frame[name], attempt[name], "publication " + name)
        same(frame["output"], attempt["output"]["point"], "output point")
        for role in ("primary", "output"):
            frame[role + "Id"] = {k: str(attempt[role][k]) for k in
                                  ("run", "operation", "graph", "submission", "point")}


def check_runtime(device, backend, viewer):
    runtime = device["instanceBackend"]
    require(isinstance(runtime, dict), "missing execution runtime")
    if backend == "vulkan":
        for details, field in ((runtime, "loaderVersion"), (device["backend"], "apiVersion")):
            version = details.get(field)
            require(isinstance(version, str) and re.fullmatch(r"[0-9]+\.[0-9]+\.[0-9]+", version)
                    and tuple(map(int, version.split("."))) >= (1, 4, 0), "invalid Vulkan " + field)
        return

    sdk = runtime.get("sdkVersion")
    require(live.positive(sdk) and int(sdk) < 2**32 and sdk == runtime.get("requestedSdkVersion"),
            "requested and loaded D3D12 SDK versions differ")
    # Compare the original Windows paths without looking up archived paths on the review machine.
    require(isinstance(viewer, str) and isinstance(runtime.get("corePath"), str),
            "missing original D3D12 deployment")
    exe = PureWindowsPath(viewer)
    require(exe.is_absolute() and exe.suffix.lower() == ".exe" and ".." not in exe.parts
            and PureWindowsPath(runtime["corePath"]) == exe.parent / "D3D12" / "D3D12Core.dll",
            "D3D12 core outside recorded Viewer deployment")


def receipts(text, backend, adapter, producer, capacity, statistics, *, viewer=None):
    require("Hub run " not in text and (capacity == MAPS or producer == "mesh"), "wrong capture mode")
    report = dict(run=None, submissions=[])
    rows = collect(text, report)
    require(report["run"] and report.get("actual") and rows[0]["event"] == "execution-run",
            "missing native Viewer run or runtime")
    single((r for r in rows if r["event"] == "execution-runtime"), "execution runtime")
    check_runtime(report["actual"]["device"], backend, viewer)
    attempts = progress(rows, report, dict(parameters=dict(publications=["initial", "unchanged"])))
    result = verify_run(rows[1:], backend, adapter, producer, False, capacity,
                        str(capacity) if statistics else None)
    join_attempts(result["frames"], attempts)
    result.update(run=report["run"], progress=report["progress"])
    return result


def inspect_lines(result):
    run = result["run"]
    header = (f"Package {result['packageId']} {result['profile']} {run['scope']} run {run['id']} "
              f"cutoff {result['cutoff']} {result['cutoffDomain']}")
    doc = result["execution"]
    primary = doc["primary"]["id"]
    output = doc["output"]["id"]["submission"] if doc["output"] else "none"
    work = "available" if doc["work"]["counts"] else "unavailable"
    profile = "summary" if doc["profile"] else "none"
    item = (f"snapshot operation={primary['operation']} submission={primary['submission']} "
            f"point={primary['point']} output={output} work={work} "
            f"items={len(doc['work']['items'] or [])} profile={profile}")
    if "scene" in doc:
        scene = doc["scene"]
        results = scene["results"]
        commands = 2 * bool(scene["work"]) + bool(scene["draw"])
        headers = sum(results[k] is not None for k in ("before", "after"))
        item += (f" commands={commands} headers={headers} inputs={int(bool(scene['section']))} "
                 f"edit={int(bool(scene['edit']))} check={int(bool(results['check']))}")
    return [header, item]


def compare(snapshot, cli, reader, opened):
    lines = cli.splitlines()
    if lines and re.fullmatch(r"Elapsed us: [0-9]+", lines[-1]):
        lines.pop()
    same(lines, inspect_lines(snapshot.result), "Capture CLI")
    same({k: v for k, v in reader.items() if k != "verifyUs"}, snapshot.result, "packaged reader")
    require(opened["schema"] == "origo.capture-mcp/1" and opened["status"] == "ok", "MCP failed")
    same(opened["selection"], snapshot.selection, "MCP selection")
    same(opened["source"], snapshot.source, "MCP source")
    for key, value in snapshot.result.items():
        same(opened[key], value, "MCP " + key)


def mcp_row(row):
    result = copy.deepcopy(row)
    for key in ("run", "operation", "scene", "revision", "sequence", "colorRevision"):
        result[key] = str(row[key])
    for role in ("primary", "output"):
        if row[role]:
            for key in ("graph", "submission", "point"):
                result[role][key] = str(row[role][key])
    return result


def check_reply(reply, endpoint, device, schema, status="ok"):
    reg = live.registration(endpoint)
    require(reply["schema"] == schema and reply["status"] == status and reply["restricted"] is False
            and reply["application"] == "viewer" and reply["endpoint"] == endpoint
            and reply["backend"] == reg["backend"] == device["backend"]
            and reply["configuration"] == device["configuration"]
            and reply["run"] == reg["run"] and reply["deviceGeneration"] == reg["generation"],
            "different live session or policy")


def check_window(rows):
    from run_window_check import verify_submission_evidence

    # Associate outputs with the current surface without assuming a particular frame rate.
    first = next(r for r in rows if r["event"] == "window-conditions")
    fps = "uncapped" if first["framePacing"] == "uncapped" else first["targetHz"]
    verify_conditions(rows, fps, vsync=first["vsyncRequested"])
    verify_submission_evidence(rows)
    verify_work(rows, "auto")
    check_work_slots(rows)
    end = single((r for r in rows if r["event"] == "work-settlement"), "work settlement")
    require(end["canDestroy"] is True and end["terminal"] is False, "unfinished Statistics")
    for row in rows:
        if row["event"] == "window-publication":
            check_drawing(row, "direct", MAPS, True)
        elif row["event"] == "window-output":
            require(row["presentExport"] is True, "missing present export")


def history_heads(rows, retained, selected, profiled):
    # Report drains settled submissions later. Only publication order establishes
    # the live ring, and Work can arrive before or after a presentation retry.
    operations = {r["sequence"]: r["operation"] for r in rows if r["event"] == "submission-evidence"}
    closing = single((r for r in rows if r["event"] == "work-settlement"), "work settlement")
    live_work = sum(r["event"] == "geometry-work" for r in rows) - closing["pendingAtClose"]
    require(0 < retained <= len(operations) and live_work >= 0, "invalid history coverage")
    order = []
    unreported = set()
    skips = {r["sceneSubmissionSequence"] for r in rows if r["event"] == "window-no-output"}
    pending = set()
    output = None
    evicted = position = optional = 0
    presented = delivered = False
    heads = [(0, 0, "0", False)]
    for row in rows:
        event = row["event"]
        if event == "window-publication":
            sequence = row["sequence"]
            op = operations[sequence]
            require(output is None and type(op) is int and op > (order[-1] if order else 0),
                    "invalid native publication order")
            unreported.add(sequence)
            output = sequence
            order.append(op)
            if row["geometryWorkStatus"] == "Submitted":
                pending.add(sequence)
            if len(order) > retained:
                evicted = order[-retained - 1]
                position += 1
            # Live publishes outside TryRenderFrame. Append and either binding
            # the output or reporting an acquire skip have both happened then.
            position += 1
            if sequence in skips:
                continue
            position += 1
        elif event in ("window-output", "window-no-output"):
            require(output == row["sceneSubmissionSequence"], "unmatched output settlement")
            output = None
            position += 1
            presented |= event == "window-output" and operations[row["sceneSubmissionSequence"]] == selected
        elif event == "geometry-work":
            sequence = row["sequence"]
            require(sequence in pending and output not in skips, "unmatched history Work delivery")
            pending.remove(sequence)
            live_work -= 1
            op = operations[sequence]
            delivered |= op == selected
            if op > evicted:
                position += 1
            else:
                # Tracked also covers a held row outside the ring. The host
                # does not project whether that hold was still active.
                optional += 1
        elif event == "submission-evidence":
            sequence = row["sequence"]
            require(sequence in unreported and sequence != output and sequence not in pending,
                    "submission reported before settlement")
            unreported.remove(sequence)
        else:
            continue

        # Live publishes after Tick. At the start of the next Tick, Report
        # drains every settled row before any further poll or publication.
        # With no timing tickets, an outstanding settled row therefore rules
        # out a tick boundary here, unless the next action could be Close.
        if live_work < 0:  # Live access was revoked before these Close deliveries.
            continue
        may_close = len(order) == len(operations) and live_work == 0
        if not profiled and not may_close and unreported - pending - {output}:
            continue
        ready = presented and delivered and selected > evicted
        heads.append((position, position + optional, str(evicted), ready))
    require(output is None and not pending, "unfinished history")
    return heads, (position, position + optional)


def check_cutoffs(rows, history, selected, queries, private, frozen):
    final = history["position"]
    require(type(final) is int and 0 < final < 2**64, "invalid final history position")
    # Profile projection can issue additional notifications without a matching
    # host event. Use only the necessary lower bound for such runs.
    profiled = any(row["event"] == "window-profile" for row in rows)
    heads, total = history_heads(rows, len(history["rows"]), selected, profiled)
    observations = {}

    def observe(cutoff, reply, targeted):
        watermark = None
        if reply is not None:
            watermark = reply["evictedThrough"]
            require(watermark == "0" or live.positive(watermark), "invalid eviction watermark")
        require((live.positive(cutoff) or (not targeted and cutoff == "0")) and int(cutoff) <= final,
                "invalid history cutoff")
        observations.setdefault(int(cutoff), []).append((watermark, targeted))

    observe(frozen, None, True)
    for reply in queries:
        observe(reply["cutoff"], reply, True)
    observe(private["cutoff"], private, False)

    # Match reads in cutoff order, including equal cutoffs at the same head.
    # Between two heads only the intervening notifications can advance position.
    # Both cumulative bounds are monotone, so the first predecessor satisfying
    # the minimum cost also allows the largest possible advance.
    previous = 0
    candidates = [(0, 0)]
    for cutoff, reads in sorted(observations.items()):
        distance = cutoff - previous
        costs = [low for low, high in candidates]
        feasible = []
        for low, high, watermark, ready in heads:
            if not all((mark is None or mark == watermark) and (not target or ready) for mark, target in reads):
                continue
            i = bisect_left(costs, low - distance)
            if i < len(candidates) and costs[i] <= low and (profiled or high - candidates[i][1] >= distance):
                feasible.append((low, high))
        require(feasible, "unreachable history cutoff, status or eviction watermark")
        candidates, previous = feasible, cutoff
    require(any(total[0] - low <= final - previous and (profiled or total[1] - high >= final - previous)
                for low, high in candidates), "inconsistent final history position")


def check_live(snapshot, folder, text, backend, adapter):
    from verify_package import decode

    rows = records(text)
    device = check_device(rows, backend, adapter, "direct")
    require("Hub run " not in text and rows[-1] == {"event": "complete", "status": "passed"},
            "incomplete or nested Viewer")
    check_window(rows)

    endpoint = single((r["endpoint"] for r in rows if r["event"] == "live-capture"), "endpoint")
    host = decode((folder / "host.json").read_bytes())
    reg = live.registration(endpoint)
    require(endpoint == host["endpoint"] and host["backend"] == backend
            and type(host["pid"]) is int and str(host["pid"]) == reg["pid"],
            "wrong Viewer process")
    doc = snapshot.result["execution"]
    primary = doc["primary"]["id"]
    row = single((r for r in rows if r["event"] == "submission-evidence"
                  and str(r["run"]) == primary["run"] and str(r["operation"]) == primary["operation"]),
                 "selected submission")
    require(primary["run"] == reg["run"] and row["output"] and row["work"] == "available",
            "expected a Direct Statistics pair")
    same(doc["publication"], {k: str(row[k]) for k in ("scene", "revision", "sequence")}, "publication")
    same(doc["color"], str(row["colorRevision"]), "scene color")
    same(doc["presentation"], row["presentation"], "presentation")
    for role in ("primary", "output"):
        graph = row[role]
        same(doc[role]["id"], dict(run=str(row["run"]), operation=str(row["operation"]),
                                   **{k: str(graph[k]) for k in ("graph", "submission", "point")}), role)
        for key in ("timing", "ns"):
            same(doc[role][key], graph[key], role + " " + key)
    same(doc["output"]["producer"], primary, "output dependency")
    require(doc["work"]["items"] is None and doc["work"]["state"] == row["work"], "wrong work scope")
    for key in ("requested", "effective"):
        same(doc["work"]["counts"][key], row[key], "frozen " + key)

    def saved(name):
        return decode((folder / (name + ".json")).read_bytes())

    # Negotiated tools describe capabilities. A listed tool need not have been called.
    same(sorted(saved("online")["tools"]), ["list_sessions", "shared_selection", "show_submission"],
         "live MCP capabilities")
    same(saved("offline")["tools"], ["open_snapshot"], "offline MCP capabilities")
    private = saved("unshared")
    check_reply(private, endpoint, device, "origo.capture-mcp/1", "not-found")
    require("selection" not in private, "unexpected shared selection")
    replies = {k: saved(k) for k in ("status", "show", "mcp", "freeze", "export")}
    for name, reply in replies.items():
        schema = "origo.capture-mcp/1" if name == "mcp" else live.SCHEMA
        check_reply(reply, endpoint, device, schema)
    same(replies["status"]["operations"],
         ["status", "latest", "show", "shared", "freeze", "export", "job", "cancel"], "live scope")
    same(replies["show"]["evidence"], row, "CLI evidence")
    same(replies["mcp"]["evidence"], mcp_row(row), "MCP evidence")
    # Live history can advance between reads. Only the frozen job and export share the cutoff.
    history = single((r["history"] for r in rows if r["event"] == "submission-settlement"), "history")
    check_cutoffs(rows, history, row["operation"], (replies["show"], replies["mcp"]),
                  private, doc["cutoff"])
    for name in ("freeze", "export"):
        reply = replies[name]
        job = reply["job"]
        live.check_job(reply, "job " + job["key"])
        require(job["kind"] == name and job["phase"] == "complete", "incomplete " + name)
        for key in ("operation", "submission", "point"):
            same(job[key], primary[key], name + " " + key)
        same(job["sequence"], doc["publication"]["sequence"], name + " sequence")
        same(job["cutoff"], doc["cutoff"], name + " cutoff")
    freeze, export = replies["freeze"]["job"], replies["export"]["job"]
    require(export["freezeId"] == freeze["id"] and export["id"] != freeze["id"]
            and export["key"] != freeze["key"] and export["directory"] == snapshot.directory.name,
            "wrong frozen export")


def verify_snapshot(directory, folder, reader):
    # Use the explicitly supplied build tool, never a module inside the evidence directory.
    require(reader.is_file(), "missing reader zipapp")
    if sys.path[0] != str(reader.resolve()):
        sys.path.insert(0, str(reader.resolve()))
    from verify_package import decode, read_selection, selected_snapshot

    snapshot = selected_snapshot(directory, read_selection(folder / "selection.json"))
    compare(snapshot, (folder / "inspect.log").read_text(encoding="utf8"),
            decode((folder / "reader.json").read_bytes()), decode((folder / "opened.json").read_bytes()))
    return snapshot


def history_controls():
    # Event order is independent of operation IDs. The first acquire skips,
    # the second presentation retries after Work, and the last delivery drains on Close.
    def publication(sequence, status="Submitted"):
        return dict(event="window-publication", sequence=sequence, geometryWorkStatus=status)

    def output(sequence, skipped=False):
        return dict(event="window-no-output" if skipped else "window-output", sceneSubmissionSequence=sequence)

    def work(sequence):
        return dict(event="geometry-work", sequence=sequence)

    def report(sequence, operation):
        return dict(event="submission-evidence", sequence=sequence, operation=operation)

    first = [publication(1), output(1, True), work(1), report(1, 1)]  # 2, 3
    third = [publication(3, "None"), output(3)]  # 9, 10
    tail = [report(3, 11), publication(4), output(4),           # evict 1, bind 13, present 14
            publication(5, "None"), output(5, True), work(4),   # evict 6, skip 17, drain 18
            dict(event="work-settlement", pendingAtClose=1), report(4, 16), report(5, 21)]
    rows = first + [publication(2), work(2), output(2), report(2, 6)] + third + tail  # 5, 6, 7

    def reply(position, evicted):
        return dict(cutoff=str(position), evictedThrough=str(evicted))

    show, mcp, private = reply(7, 0), reply(14, 1), reply(17, 6)

    def check(cli=show, sdk=mcp, unshared=private, frozen="10", final=18, stream=rows):
        history = dict(rows=[{}, {}, {}], position=final)
        check_cutoffs(stream, history, 6, [cli, sdk], unshared, frozen)

    check()
    check(cli=mcp, sdk=show)
    check(cli=mcp)
    check(sdk=reply(13, 1))
    # When Work settles before a new frame in the same Tick, that intermediate
    # position cannot be read. A separate poll tick makes the same read valid.
    second = first + [publication(2), output(2), work(2)]
    continuous = second + third + [report(2, 6)] + tail
    check(stream=second + [report(2, 6)] + third + tail)
    check(stream=continuous, cli=reply(10, 0))
    for wrong in (dict(cli=reply(1, 0)), dict(cli=reply(6, 0)), dict(sdk=reply(12, 1)),
                  dict(stream=continuous), dict(stream=continuous, cli=reply(10, 0), frozen="9"),
                  dict(sdk=reply(14, 2)), dict(sdk=reply(17, 6)), dict(frozen="6"), dict(frozen="19"),
                  dict(unshared=reply(18, 6)), dict(unshared=reply(19, 6)), dict(unshared=reply(17, 11)),
                  dict(final=17), dict(final=19)):
        try:
            check(**wrong)
        except ValueError:
            pass
        else:
            raise ValueError(f"accepted impossible history {wrong}")
        check()


def controls(args, folder):
    def run(*command):
        return subprocess.run(command, capture_output=True, check=True, timeout=20).stdout

    source = folder / "source"
    source.mkdir()
    run(args.producer, source)
    directory = source / "slice"
    doc = json.loads((directory / "execution.json").read_bytes())
    ref = dict(schema="origo.selection/1", revision="1", primary=doc["primary"]["id"],
               output=doc["output"]["id"], publication=doc["publication"], focus="output", section=None)
    selection = folder / "selection.json"
    selection.write_text(json.dumps(ref), encoding="utf8")
    (folder / "inspect.log").write_bytes(run(args.cli, "inspect", directory))
    python = [sys.executable, "-I", "-B", "-S"]
    (folder / "reader.json").write_bytes(run(*python, args.reader, directory))
    # Exercise the packaged operation in isolation. Only a real SDK session tests transport.
    script = """
import json, sys
from pathlib import Path
sys.path.insert(0, sys.argv[1])
from mcp_tools import CaptureTools
tools = CaptureTools(snapshot=Path(sys.argv[2]), selection=Path(sys.argv[3]))
assert set(tools.tools) == {"open_snapshot"}
value = tools.call("open_snapshot", {})
value.pop("handle")
print(json.dumps(dict(value, schema="origo.capture-mcp/1")))
"""
    (folder / "opened.json").write_bytes(run(*python, "-c", script, args.adapter, directory, selection))

    def verify():
        verify_snapshot(directory, folder, args.reader)

    verify()
    def reject(file, altered, label):
        original = file.read_bytes()
        file.write_bytes(altered)
        try:
            verify()
        except ValueError:
            pass
        else:
            raise ValueError("accepted changed " + label)
        file.write_bytes(original)
        verify()

    for name, path, wrong in (
        ("selection", "primary.operation", ref["primary"]["submission"]),
        ("reader", "execution.output.producer.point", ref["output"]["point"]),
        ("opened", "source.cutoff", "0"),
        ("opened", "execution.primary.id.run", int(ref["primary"]["run"])),
        ("opened", "execution.presentation", "presented"),
        ("opened", "execution.work.counts.effective", True),
    ):
        file = folder / (name + ".json")
        value = obj = json.loads(file.read_bytes())
        *keys, key = path.split(".")
        for part in keys:
            value = value[part]
        value[key] = wrong
        reject(file, json.dumps(obj).encode(), name + "." + path)
    cli = folder / "inspect.log"
    reject(cli, cli.read_bytes().replace(b"output=", b"output=0"), "CLI output")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    modes = parser.add_subparsers(dest="mode", required=True)
    capture = modes.add_parser("receipts")
    capture.add_argument("log", type=Path)
    capture.add_argument("--producer", required=True, choices=("direct", "direct-unlit", "mesh"))
    capture.add_argument("--capacity", type=int, choices=range(MAPS + 1), default=MAPS)
    capture.add_argument("--statistics", action="store_true")
    capture.add_argument("--viewer", help="original absolute Viewer executable path for D3D12")
    test = modes.add_parser("test")
    for field in ("producer", "cli", "reader", "adapter"):
        test.add_argument(field, type=Path)
    direct = modes.add_parser("direct")
    for mode in (modes.add_parser("snapshot"), direct):
        mode.add_argument("package", type=Path)
        mode.add_argument("folder", type=Path)
        mode.add_argument("--reader", required=True, type=Path)
    direct.add_argument("log", type=Path)
    for item in (direct, capture):
        item.add_argument("--backend", required=True, choices=("vulkan", "d3d12"))
        item.add_argument("--adapter", required=True)
        item.add_argument("--strict-validation", action="store_true")
    args = parser.parse_args()
    if args.mode == "test":
        history_controls()
        with tempfile.TemporaryDirectory() as root:
            controls(args, Path(root))
        print("Snapshot and history projections, rejection cases and recovery passed")
        return
    if args.mode != "snapshot":
        text = args.log.read_text(encoding="utf8", errors="replace")
        validation_evidence(text, args.backend, args.strict_validation)
    if args.mode == "receipts":
        viewer = args.viewer
        if args.backend == "d3d12" and viewer is None:
            command = json.loads(args.log.with_suffix(".command.json").read_bytes())
            require(isinstance(command, list) and command, "missing recorded Viewer command")
            viewer = command[0]
        result = receipts(text, args.backend, args.adapter, args.producer, args.capacity, args.statistics,
                          viewer=viewer)
    else:
        snapshot = verify_snapshot(args.package, args.folder, args.reader)
        if args.mode == "direct":
            check_live(snapshot, args.folder, text, args.backend, args.adapter)
        result = dict(source=snapshot.source, selection=snapshot.selection)
    print(json.dumps(result))


if __name__ == "__main__":
    main()
