"""Independent execution-snapshot/1 checks for a relocated package."""

import math
import re


SCHEMA = "origo.execution/1"
DELIVERY = ("not-selected", "budget-full", "pending", "available", "failed")
DICTIONARY = dict(time="ns", profile="summary-only",
                  workItem=["instanceSlot", "sectionIndex", "instanceGeneration", "geometryGeneration"])


def require(condition, message):
    if not condition:
        raise ValueError(message)


def fields(obj, *keys):
    require(type(obj) is dict and set(obj) == set(keys), "Unexpected snapshot fields")


def decimal(text, *, positive=False):
    require(type(text) is str and re.fullmatch("0|[1-9][0-9]{0,19}", text) and
            int(positive) <= int(text) < 2**64, "Invalid snapshot decimal")
    return int(text)


def word(value):
    require(type(value) is int and 0 <= value < 2**32, "Invalid snapshot word")
    return value


def graph(entry, output=False):
    extra = ("producer", "color") if output else ()
    fields(entry, "id", "timing", "ns", "domain", "page", "generation", "markers", *extra)
    key = entry["id"]
    fields(key, "run", "operation", "graph", "submission", "point")
    for value in key.values():
        decimal(value, positive=True)
    state = entry["timing"]
    require(state in DELIVERY, "Unknown timing state")
    recorded = state in ("pending", "available")
    decimal(entry["domain"], positive=recorded)
    decimal(entry["generation"], positive=recorded)
    decimal(entry["page"])
    require(word(entry["markers"]) or not recorded, "Missing timing markers")
    ns = entry["ns"]
    if state == "available":
        require(type(ns) is float and math.isfinite(ns) and ns >= 0, "Invalid timing result")
    else:
        require(ns is None, "Invented timing result")
    return key


def verify(doc, manifest, same):
    fields(doc, "schema", "dictionary", "cutoff", "primary", "color", "publication",
           "output", "presentation", "skip", "profile", "work")
    require(doc["schema"] == SCHEMA, "Unsupported execution schema")
    same(doc["dictionary"], DICTIONARY, "execution dictionary")
    decimal(doc["cutoff"], positive=True)
    primary = graph(doc["primary"])
    same(manifest["run"], dict(scope="native", id=primary["run"]), "execution Run")
    same(manifest["cutoffDomain"], "evidence-position", "execution cutoff domain")
    same(manifest["cutoff"], doc["cutoff"], "execution cutoff")
    decimal(doc["color"])
    pub = doc["publication"]
    if pub is not None:
        fields(pub, "scene", "sequence", "revision")
        decimal(pub["scene"], positive=True)
        decimal(pub["sequence"], positive=True)
        decimal(pub["revision"])
    profile = doc["profile"]
    if profile is not None:
        fields(profile, "primary", "generation", "position", "cutoff", "step", "draws",
               "triangles", "valid", "recovered")
        same(profile["primary"], primary, "profile origin")
        decimal(profile["generation"], positive=True)
        require(decimal(profile["position"], positive=True) <= decimal(profile["cutoff"]),
                "Profile publication after cutoff")
        for name in ("step", "draws", "triangles"):
            decimal(profile[name])
        require(type(profile["valid"]) is bool and type(profile["recovered"]) is bool,
                "Invalid profile flags")
    output, skip, status = doc["output"], doc["skip"], doc["presentation"]
    target = None
    if output is None:
        require(skip in ("none", "not-ready", "timeout", "out-of-date") and status == "none",
                "Presentation without output")
    else:
        target = graph(output, True)
        same(output["producer"], primary, "output producer")
        require(skip == "none" and status in ("offscreen", "pending", "presented",
                                               "suboptimal", "out-of-date", "failed") and
                output["color"] == doc["color"] and target["run"] == primary["run"] and
                target["operation"] == primary["operation"] and target["graph"] != primary["graph"] and
                target["submission"] != primary["submission"] and int(target["point"]) > int(primary["point"]),
                "Wrong output association")
    work = doc["work"]
    fields(work, "state", "counts", "first", "limit", "payload", "items")
    state, counts, payload, items = (work[k] for k in ("state", "counts", "payload", "items"))
    require(state in DELIVERY and (state == "not-selected" or pub is not None), "Invalid Work state")
    first, limit = word(work["first"]), word(work["limit"])
    require((limit or not first) and first + limit < 2**32, "Invalid Work range")
    if state == "available":
        fields(counts, "requested", "effective", "publication", "primary")
        same(counts["publication"], pub, "Work publication")
        same(counts["primary"], primary, "Work primary")
        require(word(counts["effective"]) <= word(counts["requested"]), "Invalid Work counts")
    else:
        require(counts is None, "Invented Work counts")
    require(payload in ("absent", "available", "expired", "too-large") and
            (payload == "absent" or (limit and counts is not None)), "Invalid payload state")
    if payload == "available":
        require(type(items) is list and len(items) <= 1024 and
                len(items) == min(limit, max(0, counts["effective"] - first)), "Wrong Work range")
        for item in items:
            require(type(item) is list and len(item) == 4, "Invalid Work item")
            for value in item:
                word(value)
    else:
        require(items is None, "Unexpected Work array")
    summary = dict(id="snapshot", target=SCHEMA, artifact="execution", primary=primary, output=target,
                   publication=pub, skip=skip, presentation=status, work=state, payload=payload,
                   timing=doc["primary"]["timing"], profile=profile)
    same(manifest["evidence"], [summary], "snapshot manifest")
    return dict(packageId=manifest["packageId"], profile=manifest["profile"], run=manifest["run"],
                cutoff=doc["cutoff"], cutoffDomain=manifest["cutoffDomain"], execution=doc)
