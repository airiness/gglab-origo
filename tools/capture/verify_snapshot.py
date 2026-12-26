"""Independent execution snapshot checks for a relocated package."""

import math
import re
import struct


SCHEMA = "origo.execution/1"
SCENE_SCHEMA = "origo.execution/2"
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
    extended = manifest["profile"] == "execution-snapshot/2"
    schema = SCENE_SCHEMA if extended else SCHEMA
    fields(doc, "schema", "dictionary", "cutoff", "primary", "color", "publication",
           "output", "presentation", "skip", "profile", "work", *(("scene",) if extended else ()))
    require(doc["schema"] == schema, "Unsupported execution schema")
    dictionary = dict(DICTIONARY)
    if extended:
        dictionary["scene"] = dict(commands="scene-commands/1", resource="work-header/1",
                                  inputs="scene-section/1", fp32="bits-column-major")
    same(doc["dictionary"], dictionary, "execution dictionary")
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
    summary = dict(id="snapshot", target=schema, artifact="execution", primary=primary, output=target,
                   publication=pub, skip=skip, presentation=status, work=state, payload=payload,
                   timing=doc["primary"]["timing"], profile=profile)
    same(manifest["evidence"], [summary], "snapshot manifest")
    result = dict(packageId=manifest["packageId"], profile=manifest["profile"], run=manifest["run"],
                cutoff=doc["cutoff"], cutoffDomain=manifest["cutoffDomain"], execution=doc)
    if extended:
        result["sceneReview"] = verify_scene(doc)
    return result


def words(values, size):
    require(type(values) is list and len(values) == size, "Wrong scene array width")
    return [word(v) for v in values]


def floats(values, size):
    result = [struct.unpack("<f", v.to_bytes(4, "little"))[0] for v in words(values, size)]
    require(all(math.isfinite(x) for x in result), "Non-finite scene values")
    return result


def object_key(key):
    fields(key, "slot", "generation")
    word(key["slot"])
    require(word(key["generation"]), "Invalid object generation")


def binding(b):
    fields(b, "instance", "section", "geometry", "defaultMaterial", "overrideMaterial", "effectiveMaterial")
    word(b["section"])
    for key in ("instance", "geometry", "defaultMaterial", "effectiveMaterial"):
        object_key(b[key])
    if b["overrideMaterial"] is not None:
        object_key(b["overrideMaterial"])
    require((b["overrideMaterial"] or b["defaultMaterial"]) == b["effectiveMaterial"],
            "Wrong effective material")


def command(key):
    fields(key, "index", "pass", "program", "variant")
    for value in key.values():
        decimal(value)


def earlier_pass(first, second):
    return all(int(first[k]) < int(second[k]) for k in ("pass", "index"))


def view(v, kind):
    fields(v, "access", "resource", "input", "output", "producer", "offsetBytes",
           "sizeBytes", "strideBytes", "kind")
    for key in ("access", "resource", "input"):
        decimal(v[key])
    for key in ("output", "producer"):
        if v[key] is not None:
            decimal(v[key])
    require(word(v["kind"]) == kind and decimal(v["offsetBytes"]) == 0, "Invalid scene view")
    size = decimal(v["sizeBytes"], positive=True)
    stride = word(v["strideBytes"])
    require((stride == 0 and v["output"] is None) if kind == 1 else size == stride == 16,
            "Invalid scene view range")


def dispatches(work, counts):
    fields(work, "append", "finalize", "bucket", "frustumCulling")
    a, f, b = work["append"], work["finalize"], work["bucket"]
    for entry in (a, f):
        fields(entry, "key", "groups", "capacity", "counts")
        command(entry["key"])
        require(all(words(entry["groups"], 3)), "Empty dispatch")
        word(entry["capacity"])
    x, y = a["counts"], f["counts"]
    view(x, 3)
    view(y, 2)
    view(b, 3)
    require(type(work["frustumCulling"]) is bool and a["capacity"] == f["capacity"]
            and f["groups"] == [1, 1, 1] and earlier_pass(a["key"], f["key"])
            and decimal(x["producer"]) < int(a["key"]["pass"])
            and decimal(x["input"], positive=True) + 1 == decimal(x["output"])
            and x["output"] == y["input"] and y["output"] is None
            and x["resource"] == y["resource"] != b["resource"]
            and b["access"] != y["access"] and b["producer"] is None
            and b["input"] == "0" and b["output"] == "1"
            and y["producer"] == a["key"]["pass"], "Invalid Work command chain")
    if counts:
        require(min(counts["requested"], a["capacity"]) == counts["effective"], "Wrong capacity")


def headers(scene, work):
    target, state = scene["target"], scene["resource"]
    results = scene["results"]
    before, after, actual = results["before"], results["after"], results["counts"]
    counts = work["counts"]
    if actual is not None:
        tested, passed, requested, invalid = words(actual, 4)
        require(counts and not invalid and requested == counts["requested"] and tested >= passed
                and (not scene["work"] or scene["work"]["frustumCulling"] or tested == passed)
                and requested >= passed and (passed or not requested), "Wrong counts")
    require(target in ("none", "counts", "bucket", "append-counts") and state in DELIVERY
            and (target == "none") == (state == "not-selected")
            and (state != "pending" or work["state"] == "pending")
            and (state != "available" or work["state"] in ("available", "failed")),
            "Wrong resource state")
    pair = target == "append-counts"
    for pre, sample in ((True, before), (False, after)):
        expected = pair or target == ("counts" if pre else "bucket")
        require((sample is not None) == (state == "available" and expected), "Missing header boundary")
        if sample is None:
            continue
        fields(sample, "pass", "resource", "version", "words")
        for key in ("pass", "resource", "version"):
            decimal(sample[key])
        values = words(sample["words"], 4)
        commands = scene["work"]
        if commands:
            dispatch = commands["append" if pair else "finalize"]
            v = commands["bucket"] if target == "bucket" else dispatch["counts"]
            require(sample["pass"] == dispatch["key"]["pass"] and sample["resource"] == v["resource"]
                    and sample["version"] == v["input" if pre else "output"], "Wrong header source")
        if pair and pre:
            require(after is not None and not any(values) and before["pass"] == after["pass"]
                    and before["resource"] == after["resource"]
                    and int(before["version"]) + 1 == int(after["version"]), "Wrong Append pair")
        elif counts:
            n, m = counts["requested"], counts["effective"]
            require(values == ([n, m, n-m, int(n != m)] if target == "bucket" else actual),
                    "Header differs from delivered Work")


def consumption(check, work, section):
    fields(check, "listIndex", "instance", "geometry", "material", "section", "mapSlot",
           "firstTriangle", "triangleCount", "indices", "localPosition", "worldPosition")
    index = word(check["listIndex"])
    require(work["counts"] and index < work["counts"]["effective"], "Check beyond Work")
    for key in ("instance", "geometry", "material"):
        object_key(check[key])
    for key in ("section", "mapSlot", "firstTriangle", "triangleCount"):
        word(check[key])
    words(check["indices"], 3)
    offset = index - work["first"]
    if work["items"] and 0 <= offset < len(work["items"]):
        require(work["items"][offset] == [check["instance"]["slot"], check["section"],
                check["instance"]["generation"], check["geometry"]["generation"]], "Wrong list key")
    local = floats(check["localPosition"], 4)
    world = floats(check["worldPosition"], 4)
    if section is None:
        return "missing-inputs"
    b = section["binding"]
    require(all(check[k] == b[k] for k in ("instance", "geometry", "section"))
            and check["material"] == b["effectiveMaterial"]
            and all(check[k] == section[k] for k in ("mapSlot", "firstTriangle", "triangleCount", "indices"))
            and check["localPosition"][:3] == section["position"] and local[3] == 1.0,
            "Consumed section differs from inputs")
    matrix = floats(section["objectToWorld"], 16)
    for i, coordinate in enumerate(world):
        terms = [matrix[4*j+i] * local[j] for j in range(4)]
        require(abs(sum(terms) - coordinate) <= 8 * 2**-23 * (1 + sum(map(abs, terms))),
                "Wrong world position")
    return "verified"


def verify_scene(doc):
    scene, pub, work = doc["scene"], doc["publication"], doc["work"]
    fields(scene, "primary", "publication", "uploadCounts", "uploadBytes", "commands", "work",
           "draw", "inputs", "section", "edit", "target", "resource", "results")
    require(pub and scene["primary"] == doc["primary"]["id"] and scene["publication"] == pub,
            "Wrong scene identity")
    revision = int(pub["revision"])
    tables = scene["uploadCounts"]
    require(type(tables) is list and len(tables) == 4, "Invalid table counts")
    sizes = [decimal(n) for n in tables]
    require(decimal(scene["uploadBytes"]) == sum(n * s for n, s in zip(sizes, (112, 64, 48, 32))),
            "Invalid table bytes")
    section, draw, edit = scene["section"], scene["draw"], scene["edit"]
    require(scene["commands"] in ("available", "failed", "not-selected")
            and (scene["commands"] == "available" or (scene["work"] is None and draw is None))
            and scene["inputs"] in ("available", "failed", "not-selected")
            and (scene["inputs"] == "available") == (section is not None), "Invalid selection")
    if scene["commands"] == "available":
        require(scene["work"] is not None or work["state"] == "not-selected",
                "Missing submitted Work commands")
        require(draw is not None or section is None or not section["rasterEnabled"],
                "Missing submitted section draw")
    if scene["work"] is not None:
        dispatches(scene["work"], work["counts"])
    if draw is not None:
        fields(draw, "key", "instanceSlot", "sectionIndex", "firstIndex", "firstVertex",
               "vertexCount", "firstInstance", "instanceCount", "geometryData")
        command(draw["key"])
        if scene["work"] is not None:
            for stage in ("append", "finalize"):
                dispatch = scene["work"][stage]["key"]
                require(earlier_pass(draw["key"], dispatch) or earlier_pass(dispatch, draw["key"]),
                        "Section draw conflicts with Work pass order")
        view(draw["geometryData"], 1)
        source = draw["geometryData"]["producer"]
        require(source is None or int(source) < int(draw["key"]["pass"]), "Invalid geometry producer")
        for k, v in draw.items():
            if k not in ("key", "geometryData"):
                word(v)
    if edit is not None:
        fields(edit, "revision", "previous", "binding")
        binding(edit["binding"])
        if edit["previous"] is not None:
            object_key(edit["previous"])
        require(decimal(edit["revision"], positive=True) <= revision
                and edit["previous"] != edit["binding"]["overrideMaterial"], "Invalid edit")
    if section is not None:
        fields(section, "binding", "mapSlot", "firstTriangle", "triangleCount", "indices",
               "position", "objectToWorld", "linearRgba", "rasterEnabled", "upload")
        b = section["binding"]
        binding(b)
        require((edit is None or edit["binding"] == b) and type(section["rasterEnabled"]) is bool
                and word(section["mapSlot"]) >= b["section"] and word(section["triangleCount"]),
                "Invalid section")
        word(section["firstTriangle"])
        words(section["indices"], 3)
        for k, n in (("position", 3), ("objectToWorld", 16), ("linearRgba", 4)):
            floats(section[k], n)
        u = section["upload"]
        if u is not None:
            fields(u, "slot", "revision", "material", "sizeBytes")
            object_key(u["material"])
            require(sizes[3] and u["sizeBytes"] == "32" and word(u["slot"]) == section["mapSlot"]
                    and u["material"] == b["effectiveMaterial"]
                    and decimal(u["revision"], positive=True) <= revision, "Invalid mapping upload")
        if draw is not None:
            require(section["rasterEnabled"] and draw["instanceSlot"] == b["instance"]["slot"]
                    and draw["sectionIndex"] == b["section"] and draw["instanceCount"] == 1
                    and draw["firstVertex"] == draw["firstInstance"] == 0
                    and draw["firstIndex"] == 3 * section["firstTriangle"]
                    and draw["vertexCount"] == 3 * section["triangleCount"], "Invalid section draw")
    fields(scene["results"], "before", "after", "check", "counts")
    headers(scene, work)
    check = scene["results"]["check"]
    status = consumption(check, work, section) if check is not None else (
        "pending" if work["state"] == "pending" else "unavailable")
    return dict(consumption=status, resource=scene["resource"], inputs=scene["inputs"],
                commands=scene["commands"], edit=edit is not None)


def override_history(reports):
    """Check a static section from a checkpoint through one override per publication."""
    initial = reports[0]["execution"]
    start = initial["scene"]["section"]
    require(start is not None, "Missing override checkpoint")
    previous = start["binding"]["overrideMaterial"]
    first = initial["publication"]
    sequence, revision = int(first["sequence"]), int(first["revision"])
    last = sequence
    last_point = 0
    used = set()
    gap = None
    verified = []
    for i, report in enumerate(reports):
        doc = report["execution"]
        pub, scene = doc["publication"], doc["scene"]
        section, edit = scene["section"], scene["edit"]
        current = int(pub["sequence"])
        primary = doc["primary"]["id"]
        point = int(primary["point"])
        require(report["run"] == reports[0]["run"] and pub["scene"] == first["scene"]
                and (not i or current > last) and point > last_point, "Crossed override history")
        # Each operation publishes once on the Run's graphics queue. Its output shares
        # the operation but owns a separate graph, submission and queue point.
        identities = {("operation", primary["operation"])}
        for graph_entry in (doc["primary"], doc["output"]):
            if graph_entry:
                identities.update((k, graph_entry["id"][k]) for k in ("graph", "submission", "point"))
        require(used.isdisjoint(identities), "Crossed override history")
        used.update(identities)
        last_point = point
        if report["sceneReview"]["consumption"] == "verified":
            verified.append(current)
        if section:
            require(all(section[k] == start[k] for k in start if k not in ("binding", "upload", "linearRgba"))
                    and all(section["binding"][k] == start["binding"][k]
                            for k in ("instance", "section", "geometry", "defaultMaterial")),
                    "Changed static section")
        if i and gap is None:
            if current != last + 1 or edit is None or section is None or int(pub["revision"]) != revision+i:
                gap = last+1
            else:
                require(edit["revision"] == pub["revision"] and edit["previous"] == previous,
                        "Broken override transition")
                effective = section["binding"]["effectiveMaterial"]
                old = previous or start["binding"]["defaultMaterial"]
                changed = effective != old
                require((section["upload"] is not None) == changed
                        and (not changed or section["upload"]["revision"] == edit["revision"])
                        and scene["uploadCounts"] == ["0", "0", "0", str(int(changed))],
                        "Upload differs from the override transition")
                previous = section["binding"]["overrideMaterial"]
        last = current
    return dict(through=str(gap-1 if gap else last), gap=str(gap) if gap else None,
                verifiedConsumption=[str(n) for n in verified])
