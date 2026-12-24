"""Cross-check independent graph packages against submissions, outside the producing process."""


def require(condition, reason):
    if not condition:
        raise ValueError(reason)


def submissions(log, run=None):
    keys = ("run", "operation", "graph", "submission", "point")
    for line in log.splitlines():
        if line.startswith("Graph receipt "):
            _, _, name, role, *values = line.split()
            require(len(values) == len(keys) + 1 and all(
                value.isascii() and value.isdigit() and 0 < int(value) < 2**64 for value in values),
                "Invalid graph receipt")
            require(run is None or values[0] == run, "Wrong graph run")
            yield dict(step=name, role=role, id=dict(zip(keys, values)), color=values[-1])


def verify_graphs(rows, read, profiled):
    expected = [("quadrants", "primary"), ("quadrants", "output"), ("clear", "primary")]
    require([(row["step"], row["role"]) for row in rows] == expected, "Wrong submitted graph roles")
    receipts = {(row["step"], row["role"]): (row["id"], row["color"]) for row in rows}
    producer, color = receipts["quadrants", "primary"]
    output, imported = receipts["quadrants", "output"]
    clear, next_color = receipts["clear", "primary"]
    require(producer["run"] == output["run"] == clear["run"]
            and producer["operation"] == output["operation"] != clear["operation"]
            and all(len({row["id"][key] for row in rows}) == len(rows) for key in ("graph", "submission"))
            and int(producer["point"]) < int(output["point"]) < int(clear["point"])
            and color == imported and int(color) < int(next_color), "Crossed graph receipts")
    versions = {}
    for step, name in enumerate(("quadrants", "clear"), 1):
        primary, revision = receipts[name, "primary"]
        with_output = name == "quadrants"
        pair = [read(f"{name}-{state}") for state in ("pending", "settled")]
        versions[name] = pair
        for settled, report in enumerate(pair):
            doc = report["execution"]
            require(report["profile"] == "execution-snapshot/1" and "scene" not in doc and
                    doc["publication"] is None and doc["color"] == revision and doc["skip"] == "none"
                    and doc["work"] == dict(state="not-selected", counts=None, first=0,
                                             limit=0, payload="absent", items=None),
                    "Invented scene, acquisition or Work")
            require((doc["output"] is not None) == with_output and
                    doc["presentation"] == ("offscreen" if with_output else "none"),
                    "Borrowed output or presentation")
            for role in (("primary", "output") if with_output else ("primary",)):
                graph = doc[role]
                # One marker pair per graph. Only Clear requested an extra pair for its body.
                require(graph["id"] == receipts[name, role][0]
                        and graph["markers"] == (2 if with_output else 4)
                        and graph["timing"] == ("available" if settled else "pending")
                        and (graph["ns"] is not None) == bool(settled),
                        "Wrong graph owner, one-shot observation or timing cutoff")
                if settled:
                    require(pair[0]["execution"][role] == dict(graph, timing="pending", ns=None),
                            "Changed graph identity or timing page between cutoffs")
            if with_output:
                require(doc["output"]["producer"] == primary and doc["output"]["color"] == imported,
                        "Wrong composite source")
            profile = doc["profile"]
            require((profile is not None) == (profiled and bool(settled)),
                    "Wrong independent profile coverage")
            if profile:
                require(profile["step"] == str(step) and profile["draws"] == str(int(with_output))
                        and profile["triangles"] == "0", "Wrong independent workload")
    first, last = versions["quadrants"], versions["clear"]
    require(len({r["packageId"] for r in first + last}) == 4 and
            int(first[0]["cutoff"]) < int(last[0]["cutoff"]) < int(last[1]["cutoff"])
            == int(first[1]["cutoff"]), "Wrong independent freeze boundaries")
    return versions
