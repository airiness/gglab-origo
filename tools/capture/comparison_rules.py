"""Fixed comparison rules. Keep physical locators on their own side."""

from collections import Counter
import hashlib
import json
import math
import re

from capture_features import VIEWER
from measurement import number
from verify_package import require

QUESTIONS = ("alignment", "counts", "work", "graph", "resources", "image", "performance")
POSITION_EPSILON = 2e-6
COUNT_FIELDS = ("capacity", "requestedCount", "effectiveCount", "droppedCount", "overflow")
if VIEWER:
    from courtyard_reference import INSTANCES
    PLACEMENTS = [instance[2] for instance in INSTANCES]
    require(len(set(PLACEMENTS)) == len(PLACEMENTS), "Ambiguous fixed courtyard placement")


def outcome(status, reason, **detail):
    return dict(status=status, reason=reason, **detail)


def combined(rows):
    for status in ("different", "out-of-tolerance", "incompatible", "insufficient", "legal-prefix",
                   "legal-reorder", "equivalent"):
        if any(row["status"] == status for row in rows.values()):
            return status
    return "insufficient"


def placement(slot):
    # Fixed layout and generation checks run separately on each side. Unknowns never match.
    require(VIEWER, "Cannot compare placements without the Viewer courtyard rules")
    return PLACEMENTS[slot] if 0 <= slot < len(PLACEMENTS) else None


def logical_items(entry):
    return [json.dumps([placement(i["instanceSlot"]), i["sectionIndex"]], separators=(",", ":"))
            for i in entry["list"][:entry["effectiveCount"]]]


def positions(keys):
    result = {}
    for index, key in enumerate(keys):
        result.setdefault(key, []).append(index)
    return result


def compare_prefix(left, right, event):
    a, has_a = left.work[event]
    b, has_b = right.work[event]
    if not has_a or not has_b:
        return outcome("insufficient", "Detailed lists and consumption required", left=has_a, right=has_b)
    x, y = logical_items(a), logical_items(b)
    cx, cy = Counter(x), Counter(y)
    ix, iy = positions(x), positions(y)
    evidence = dict(leftIndices=ix, rightIndices=iy, leftExcess=cx-cy, rightExcess=cy-cx,
                    leftError=left.content_errors.get(event), rightError=right.content_errors.get(event))
    if evidence["leftError"] or evidence["rightError"]:
        return outcome("different", "Invalid fixed array, reservation or consumption", **evidence)
    if a["capacity"] != b["capacity"]:
        return outcome("incompatible", "Different reservation limits", **evidence)
    if any(a[k] != b[k] for k in COUNT_FIELDS):
        return outcome("different", "Different counts", **evidence)
    if not a["overflow"] and cx != cy:
        return outcome("different", "Untruncated multiplicity mismatch", **evidence)
    # For truncated lists both complete prefix proofs still apply, even with no common keys.
    maximum = 0
    for key in sorted(cx.keys() & cy.keys()):
        for i, j in zip(ix[key], iy[key]):
            for field in ("localPosition", "worldPosition"):
                for channel, (u, v) in enumerate(zip(a["checks"][i][field], b["checks"][j][field])):
                    if abs(v-u) > maximum:
                        maximum = abs(v-u)
                        evidence["maximumAt"] = dict(key=key, left=i, right=j, field=field,
                                                     component=channel, reference=u, candidate=v)
    evidence.update(maxAbsoluteDelta=maximum, comparedPositions=sum((cx & cy).values()))
    if maximum > POSITION_EPSILON:
        return outcome("out-of-tolerance", "Consumer position mismatch", **evidence)
    if cx != cy:
        return outcome("legal-prefix", "Independently valid truncated reservations", **evidence)
    if x != y:
        return outcome("legal-reorder", "Same multiplicities in different reservation order", **evidence)
    return outcome("equivalent", "Effective prefix and consumption within tolerance", **evidence)


def compare_work(left, right, detailed):
    rows = {}
    if left.window and right.window:
        # A stopped window may declare a much larger target than its bounded member array.
        if any(w["members"] != w["targetMembers"] for w in (left.window, right.window)):
            rows["coverage"] = outcome("insufficient", "Window stopped before its target",
                                       windows=[dict(actual=w["members"], target=w["targetMembers"])
                                                for w in (left.window, right.window)])
        events = [str(i+1) for i in range(max(left.window["members"], right.window["members"]))]
    else:
        events = sorted(left.work.keys() | right.work.keys())
    for event in events:
        if event not in left.work or event not in right.work:
            rows[event] = outcome("insufficient", "Missing event or counts")
        elif detailed:
            rows[event] = compare_prefix(left, right, event)
        else:
            a, b = [{k: s.work[event][0][k] for k in COUNT_FIELDS} for s in (left, right)]
            rows[event] = outcome("equivalent" if a == b else "different", "Finalize counters",
                                  left=a, right=b)
    return outcome(combined(rows), "Placement and section" if detailed else "Effective count range",
                   source="Frozen member Work" if left.window else "Geometry Work delivery",
                   range="list[0:effectiveCount]" if detailed else "Finalize", events=rows)


def labels(records):
    counts = Counter()
    result = []
    for record in records:
        name = record["name"]
        counts[name] += 1
        result.append(f"{name}#{counts[name]}")
    return result


def normalize_graph(graph):
    passes, resources = labels(graph["passes"]), labels(graph["resources"])
    result = {lane: dict(passes=[], commands=[], exports=[], synchronization=[], resources=[])
              for lane in ("business", "observation")}

    def lane(name):
        return "observation" if "work" in name.lower() else "business"

    def access(item):
        require(0 <= item["resource"] < len(resources), "Unknown resource")
        value = dict(item, resource=resources[item["resource"]], sources=[])
        for source in item["sources"]:
            ref = dict(source)
            if "producer" in ref:
                require(0 <= ref["producer"] < len(passes), "Unknown producer")
                ref["producer"] = passes[ref["producer"]]
            if "importedRevision" in ref:
                ref.pop("importedRevision")
                ref["import"] = value["resource"]
            value["sources"].append(ref)
        return value

    for label, resource in zip(resources, graph["resources"]):
        result[lane(label)]["resources"].append(dict(resource, name=label))
    for index, p in enumerate(graph["passes"]):
        require(index == p["index"], "Pass ordinal mismatch")
        result[lane(p["name"])]["passes"].append(dict(name=passes[index], kind=p["kind"],
                                                       accesses=[access(a) for a in p["accesses"]]))
    for cmd in graph["commands"]:
        require(0 <= cmd["pass"] < len(passes), "Unknown command pass")
        label = passes[cmd["pass"]]
        normalized = dict(cmd)
        normalized["pass"] = label
        if "inputs" in cmd:
            # Shaderc derives both IDs from qualified names. Deployment hashes alone
            # cannot identify which program and variant this command selected.
            inputs = cmd["inputs"]
            for key in ("programId", "variantId"):
                require(key in inputs, f"Missing shader input {key}")
                number(inputs[key])
            words = dict(inputs.get("uint32", {}))
            if "instanceSlot" in words:
                words["placement"] = placement(words.pop("instanceSlot"))
                require(words["placement"] is not None, "Unmapped instance")
            normalized["inputs"] = dict(inputs, uint32=words)
        result[lane(label)]["commands"].append(normalized)
    exports = labels([{"name": resources[e["resource"]]} for e in graph["exports"]])
    for item in graph["exports"]:
        normalized = access(item)
        result[lane(normalized["resource"])]["exports"].append(normalized)

    # Keep ranges and hazard relationships but replace graph-local numbers before comparison.
    hazards = {}
    for line in graph["synchronization"].splitlines():
        tag, _, body = line.partition(" ")
        if not re.fullmatch(r"h\d+", tag):
            body = line
        body = re.sub(r"\br(\d+)\b", lambda m: resources[int(m[1])], body)
        body = re.sub(r"\b(?:pass |p)(\d+)\b", lambda m: passes[int(m[1])], body)
        body = re.sub(r"\bexport (\d+)\b", lambda m: "export " + exports[int(m[1])], body)
        body = re.sub(r"\bimport (\d+)\b", lambda m: "import " + resources[int(m[1])], body)
        body = re.sub(r"\bh\d+\b", lambda m: "{" + hazards[m[0]] + "}", body)
        if re.fullmatch(r"h\d+", tag):
            hazards[tag] = digest(body)
        result["observation" if "observation" in body else lane(body)]["synchronization"].append(body)
    return result


def digest(value):
    return hashlib.sha256(json.dumps(value, sort_keys=True, separators=(",", ":")).encode()).hexdigest()


def compare_graphs(left, right):
    if left.topology is None or right.topology is None:
        return outcome("insufficient", "Incomplete publication or snapshot set")
    if left.topology != right.topology:
        return outcome("different", "Publication or output role mismatch",
                       left=left.topology, right=right.topology)
    if left.case == "independent-graph":
        return outcome("equivalent", "Primary and optional output submissions, pending and settled",
                       topology=left.topology, uncovered=["commands", "accesses", "resource values"])
    if not left.graphs or left.graphs.keys() != right.graphs.keys():
        return outcome("insufficient", "No matched graph records")
    graphs = {}
    for event in left.graphs:
        x, y = (normalize_graph(side.graphs[event]) for side in (left, right))
        lanes = {}
        for lane in x:
            a, b = x[lane], y[lane]
            changes = {}
            for field in a:
                if a[field] == b[field]:
                    continue
                i = next((i for i, pair in enumerate(zip(a[field], b[field])) if pair[0] != pair[1]),
                         min(len(a[field]), len(b[field])))
                changes[field] = dict(index=i, left=a[field][i:i+1], right=b[field][i:i+1],
                                      leftCount=len(a[field]), rightCount=len(b[field]))
            lanes[lane] = outcome("different" if changes else "equivalent", "Ordered graph semantics",
                                  leftSha256=digest(a), rightSha256=digest(b), firstChanges=changes)
        status = combined(lanes)
        if (lanes["business"]["status"] == "equivalent"
                and left.conditions["inspection"] != right.conditions["inspection"]):
            status = "equivalent"
        graphs[event] = outcome(status, "Business with separate observation changes", lanes=lanes)
    return outcome(combined(graphs), "Publication, role, pass occurrence and access", events=graphs)


def compare_resources(left, right):
    if left.section and right.section:
        a, b = left.section, right.section
        if any(s["resource"] != "available" or s["work"] is None for s in (a, b)):
            return outcome("insufficient", "Missing command or header boundary")
        if a["target"] != b["target"]:
            return outcome("incompatible", "Different header targets")
        values = [{k: v["words"] for k, v in s["results"].items() if k in ("before", "after") and v}
                  for s in (a, b)]
        return outcome("equivalent" if values[0] == values[1] else "different",
                       "Header bytes only, no input or workload equivalence", target=a["target"],
                       layout="uint32[4]", offsetBytes=0, left=values[0], right=values[1])
    if not left.work or not right.work or left.window or right.window:
        return outcome("insufficient", "Missing compatible resource samples")
    result = compare_work(left, right, True)
    result.update(layout="Effective Detailed check records, local and world float4 positions",
                  uncovered=["unobserved resources", "unused storage"])
    return result


def compare_images(left, right, threshold, output):
    if not left.images or left.images.keys() != right.images.keys():
        return outcome("insufficient", "Missing raw pixels at the requested stage")
    rows = {}
    for name, (w, h, channels, a) in left.images.items():
        width, height, n, b = right.images[name]
        if (w, h, channels) != (width, height, n):
            return outcome("incompatible", "Pixel layout mismatch")
        # Each channel is one unsigned byte. Include alpha for the clear readback.
        delta = bytes(abs(u-v) for u, v in zip(a, b))
        peak = max(delta)
        pixel, channel = divmod(delta.index(peak), channels)
        peaks = bytes(max(delta[i:i+channels]) for i in range(0, len(delta), channels))
        filename = name + "-delta.ppm"
        with (output / filename).open("xb") as f:
            f.write(f"P6\n{w} {h}\n255\n".encode())
            f.write(bytes(x for x in peaks for _ in range(3)))
        above = None if threshold is None else sum(d > threshold for d in peaks)
        status = "insufficient" if above is None else ("out-of-tolerance" if above else "equivalent")
        if left.content_errors.get("image") or right.content_errors.get("image"):
            status = "different"
        rows[name] = outcome(status, "Maximum absolute channel error", diff=filename,
                             stage="composite" if channels == 3 else "clear-readback",
                             encoding="sRGB RGB8" if channels == 3 else "linear RGBA8",
                             region=[0, 0, w, h], maxDelta=peak, changedPixels=w*h-peaks.count(0),
                             pixelsAboveThreshold=above, meanAbsolute=sum(delta)/len(delta),
                             rmse=math.sqrt(sum(x*x for x in delta)/len(delta)),
                             maximumAt=dict(x=pixel % w, y=pixel // w, channel="RGBA"[channel],
                                            left=a[delta.index(peak)], right=b[delta.index(peak)]))
    return outcome(combined(rows), "Cross-backend threshold required" if threshold is None else
                   "Full-frame decoded pixels against left", images=rows)


def performance(left, right, table):
    a, b = left.window, right.window
    if not a or not b:
        return outcome("insufficient", "No verified measurement pair")
    metrics = {}
    for metric in ("cpuNs", "sceneNs", "outputNs", "sceneNsPerEffectiveItem", "effectiveItems"):
        x, y = a[metric], b[metric]
        metrics[metric] = dict(left=x, right=y, delta={k: y[k]-x[k] for k in ("p50", "p95", "max")
                                                      if k in x and k in y})
    coverage = ("members", "targetMembers", "excluded", "missingRequired", "pendingAtCutoff", "states",
                "stop", "zeroWorkExcluded", "method", "success", "businessValid", "complete")
    mismatches = [row["field"] for row in table if "performance" in row["affects"] and
                  row["state"] in ("allowed-change", "unexpected")]
    if compare_work(left, right, False)["status"] == "different":
        mismatches.append("effective workload")
    return outcome("incompatible" if mismatches else "insufficient",
                   "Descriptive window statistics only", mismatches=mismatches, metrics=metrics,
                   coverage=[{k: w[k] for k in coverage} for w in (a, b)],
                   missing=["paired experiment", "cache controls"], improvement=None)


def condition_table(left, right):
    rows = []
    strict = {"case", "shot", "view", "extent", "input", "version", "start", "fixture", "criterion"}
    fields = left.conditions.keys() | right.conditions.keys() | {"case", "input"}
    for key in sorted(fields):
        x, y = (s.case if key == "case" else s.conditions.get(key) for s in (left, right))
        state = ("missing" if x is None or y is None else "match" if x == y else
                 "unexpected" if key in strict else "allowed-change")
        if key == "deployment" and state == "allowed-change":
            # Additional observation shaders and backend-specific binaries are expected.
            same_build = all(left.conditions[k] == right.conditions[k] for k in ("configuration", "backend"))
            if same_build and any(x[k] != y[k] for k in x.keys() & y.keys()):
                state = "unexpected"
        affects = list(QUESTIONS) if key in strict else ["alignment", "performance"]
        if key in ("deployment", "observations", "inspection", "profiled"):
            affects.append("graph")
        if key == "capacity":
            affects.extend(["counts", "work", "resources", "graph"])
        if key == "backend":
            affects.append("image")
        rows.append(dict(field=key, left=x, right=y, state=state, affects=affects))
    if left.window or right.window:
        for key in ("pairedExperiment", "cacheControls"):
            rows.append(dict(field=key, left=None, right=None, state="missing", affects=["performance"]))
    return rows


def compare(left, right, selected, threshold, output):
    table = condition_table(left, right)
    if threshold is None and any(r["field"] == "backend" and r["state"] == "match" for r in table):
        threshold = 0
    report = dict(conditions=table, thresholds=dict(maxChannelDelta=threshold,
                  absolutePosition=POSITION_EPSILON, counts=0, headerWords=0), questions={})
    answers = report["questions"]
    report["variables"] = [r["field"] for r in table if r["state"] == "allowed-change"]
    unexpected = [r["field"] for r in table if r["state"] == "unexpected"]
    missing = [r["field"] for r in table if r["state"] == "missing" and "alignment" in r["affects"]]
    native = left.ref["run"]["scope"] == right.ref["run"]["scope"] == "native"
    if native and left.ref["run"] == right.ref["run"]:
        unexpected.append("same native Run")
    if any(s.ref["sourceType"] == "archive" for s in (left, right)):
        if {p["packageId"] for p in left.ref["packages"]} & {p["packageId"] for p in right.ref["packages"]}:
            unexpected.append("same archive")
    if left.case == "viewer-courtyard" and set(left.work) != set(right.work):
        missing.append("matched publication role")
    for q in selected:
        if unexpected:
            result = outcome("incompatible", "Input, deployment or identity conflict", fields=unexpected)
        elif q == "alignment":
            if left.topology is None or right.topology is None:
                missing.append("complete logical steps")
            if missing:
                result = outcome("insufficient", "Unproven input or deployment", fields=missing)
            elif left.topology != right.topology:
                result = outcome("different", "Logical publication or output mismatch")
            else:
                result = outcome("equivalent", "Logical steps under listed variations")
        elif q == "performance":
            result = performance(left, right, table)
        elif q == "image":
            result = compare_images(left, right, threshold, output)
        elif q == "graph":
            result = compare_graphs(left, right)
        elif q == "resources":
            result = compare_resources(left, right)
        else:
            result = compare_work(left, right, q == "work")
        answers[q] = result
    return report
