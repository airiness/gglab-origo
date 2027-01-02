"""Resolve each side locally. Never follow an execution-supplied path or launch a host."""

from pathlib import Path
import re
import stat
import subprocess
import sys
from types import SimpleNamespace

from capture_features import VIEWER
from d3d12_diagnostics import D3D12_DEBUG_ENV
from graph_receipts import verify_graphs
from replay import collect
from verify_package import (CLEAR_FILES, HEIGHT, MAX_METADATA_BYTES, MAX_PAYLOAD_BYTES, NPY, WIDTH,
                            check_validation, decode, digest, inventory, load_manifest, not_reparse_point, read,
                            read_execution, require, same, verify_clear, verify_detailed,
                            verify_measurement)
from vulkan_layers import layer_settings


def directory(path):
    info = path.lstat()
    require(stat.S_ISDIR(info.st_mode) and not_reparse_point(info), "Invalid directory " + path.name)
    return path


def package(root, reference, entry=None):
    manifest = load_manifest(root)
    profile = manifest["profile"]
    sha = digest(read(root / "manifest.json", MAX_METADATA_BYTES, entry=True))
    locator = dict(packageId=manifest["packageId"], profile=profile, run=manifest["run"],
                   cutoff=manifest["cutoff"], manifestSha256=sha)
    if entry is not None:
        same(entry, dict(locator, path=reference), "replay package reference")
    locator.update(path=reference, cutoffDomain=manifest.get("cutoffDomain", "graphics-point"),
                   artifacts=manifest["artifacts"], evidence=manifest["evidence"])
    if profile == "viewer-detailed/1":
        verdict = verify_detailed(root, manifest)
        data = decode(read(root / "detailed.json", MAX_METADATA_BYTES))
        locator["verification"] = verdict
    elif profile == "measurement-window/1":
        verdict = verify_measurement(root, manifest)
        data = decode(read(root / "measurement.json", MAX_PAYLOAD_BYTES), measurement=True)
        locator["verification"] = dict(success=verdict["success"], memberSetSha256=verdict["memberSetSha256"])
    elif profile == "offscreen-clear/1":
        verdict = verify_clear(root, manifest, False)
        data = inventory(root, manifest, CLEAR_FILES)
        locator["verification"] = verdict
    elif profile in ("execution-snapshot/1", "execution-snapshot/2"):
        verdict = read_execution(root, manifest)
        data = verdict["execution"]
        locator["verification"] = dict(scene=verdict.get("sceneReview"), verified=True)
    else:
        raise ValueError("Unsupported capture profile")
    return locator, verdict, data


# Compare the view separately from the shot and animation phase.
VIEW_FIELDS = ("extent", "worldToView", "verticalFovRadians", "nearPlaneMeters",
               "clearColor", "directionalLight", "light")


def view(frame):
    return {k: frame[k] for k in VIEW_FIELDS if k in frame}


def device(info):
    adapter = info.get("adapter", info)
    identity = adapter.get("luid") or adapter.get("uuid")
    if identity and identity.startswith("luid:"):
        identity = identity[5:]
    return dict(backend=info.get("backendKind", info.get("backend")), adapter=identity,
                driver=adapter.get("driver") or adapter.get("details", {}).get("driverVersion"),
                configuration=info.get("configuration"), binding=info.get("binding"))


def validation_settings(case, backend, strict):
    if case == "viewer-measurement" and not strict:
        return {"VK_LOADER_LAYERS_DISABLE": "~all~", D3D12_DEBUG_ENV: "0"}
    if backend == "d3d12":
        return {D3D12_DEBUG_ENV: "1" if strict else "0"}
    return layer_settings("sync") if strict else {}


class Side:
    def __init__(self, root):
        self.root = root.absolute()
        self.ref = dict(source=str(self.root), packages=[], files={}, missing=[], steps=[])
        self.conditions = {}
        self.images = {}
        self.graphs = {}
        self.work = {}
        self.section = None
        self.window = None
        self.topology = None
        self.failed = False
        self.content_errors = {}
        self.case = None

    def file(self, name, expected, limit=MAX_METADATA_BYTES):
        require(isinstance(expected, str) and re.fullmatch("[0-9a-f]{64}", expected),
                "Invalid " + name + " digest")
        raw = read(self.root / name, limit)
        sha = digest(raw)
        same(sha, expected, name + " digest")
        self.ref["files"][name] = sha
        return raw

    def optional(self, name, expected):
        try:
            return self.file(name, expected)
        except FileNotFoundError:
            self.ref["missing"].append(name)
            return None

    def open(self):
        directory(self.root)
        if (self.root / "replay.json").exists():
            # Only the root record has no parent to supply its expected digest.
            raw = read(self.root / "replay.json", MAX_PAYLOAD_BYTES)
            self.ref["files"]["replay.json"] = digest(raw)
            self.replay(decode(raw))
        else:
            locator, verdict, data = package(self.root, ".")
            self.ref.update(run=locator["run"], sourceType="archive")
            self.ref["packages"].append(locator)
            profile = locator["profile"]
            if profile == "viewer-detailed/1":
                self.case = "viewer-courtyard"
                self.conditions.update(device(data["device"]), shot=data["shot"], extent=data["work"]["extent"], view=view(data["work"]),
                                       inspection="detailed", capacity=data["work"]["capacity"])
                self.ref["steps"].append(dict(event="selected-view", receipt=data["receipt"]))
                self.detailed("selected-view", verdict, data)
            elif profile == "offscreen-clear/1":
                self.case = "offscreen-clear"
                self.clear(verdict, data)
            elif profile == "measurement-window/1":
                self.case = "viewer-measurement"
                self.measured(verdict, data)
            else:
                self.case = profile
                self.ref["steps"].append({k: data[k] for k in ("publication", "primary", "output")})
                # No stable asset key or fixed event is carried by a bare snapshot.
                self.ref["missing"].append("logical event and asset binding")
                if "scene" in data:
                    s = self.section = data["scene"]
                    self.ref["selection"] = s
        self.ref.update(case=self.case, conditions=self.conditions)
        return self

    def choose_publication(self, event):
        require(self.case == "viewer-courtyard", "Publication selection requires a courtyard delivery")
        # An import identifies one view, not its position in a later host's publication history.
        original = "selected-view" if self.ref["sourceType"] == "archive" else event
        self.ref["workSelection"] = dict(localEvent=original, comparisonEvent=event)
        self.work = {event: self.work[original]}
        if original in self.content_errors:
            self.content_errors[event] = self.content_errors[original]

    def replay(self, result):
        require(result["schema"] == "origo.replay-result/1" and
                result["status"] in ("passed", "failed", "running"), "Invalid replay result")
        self.case = result.get("case")
        self.ref.update(sourceType="replay", run=result["run"], producerStatus=result["status"],
                        stage=result["stage"], hostExitCode=result.get("hostExitCode"))
        if result["status"] != "passed":
            self.failed = True
            self.ref.update(error=result.get("error"), submissions=result["submissions"], log=result.get("log"))
            return
        require(result["stage"] == "complete" and result["hostExitCode"] == 0
                and result["run"]["scope"] == "native" and int(result["run"]["id"]) > 0,
                "Incomplete successful replay")
        check = decode(self.file("check.json", result["checkSha256"]))
        recipe, plan = check["recipe"], check["plan"]
        same(recipe, decode(self.file("recipe.json", result["recipeSha256"])), "original recipe")
        same(result["conditions"], plan["conditions"], "effective conditions")
        require(check["schema"] == "origo.replay-check/1" and check["execution"] == "not-started"
                and recipe["case"] == self.case and recipe["caseVersion"] == result["caseVersion"] == 1
                and recipe["mode"] == result["mode"] and result["inputSha256"] == recipe["inputSha256"]
                and result["recipeSha256"] == check["recipeSha256"] and check["status"] == "valid",
                "Invalid recipe linkage")
        # Only the adjacent trusted CPU checker can interpret recipes, even for relocated runs.
        input_bytes = self.optional("input.json", result["inputSha256"])
        checker = Path(sys.argv[0]).resolve().with_name("origo-capture" + (".exe" if sys.platform == "win32" else ""))
        cmd = [checker, "check-recipe", self.root / "recipe.json", self.root / "input.json"]
        if "environmentSha256" in check:
            self.conditions["environment"] = None
            if self.optional("environment.json", check["environmentSha256"]):
                self.conditions["environment"] = check["environmentSha256"]
                cmd.extend(["--environment", self.root / "environment.json"])
        if input_bytes:
            verdict = subprocess.run(cmd, capture_output=True, timeout=30)
            require(verdict.returncode == 0, "Recipe rejected by the current fixed registry")
            actual = decode(verdict.stdout)
            same(actual["plan"], plan, "registered plan")
            self.conditions["input"] = result["inputSha256"]
        self.ref.update(declaredInput=recipe["inputSha256"], mode=recipe["mode"], overrides=recipe["overrides"], original=recipe["conditions"],
                        effective=plan["conditions"], cutoff=recipe["cutoff"], parameters=plan["parameters"])
        strict = result["strictValidation"]
        require(type(strict) is bool, "Invalid strict validation request")
        self.ref["strictValidation"] = strict
        self.conditions.update(start=recipe["start"], version=recipe["caseVersion"],
                               observations=plan["observations"], validation=None)
        params = plan["parameters"]
        self.conditions.update(extent=params["setup"]["resolution"] if self.case == "offscreen-clear"
                               else params["extent"], fixture=params["fixture"], criterion=recipe["criterion"])
        deployed = result["deployment"]
        required = {"tool", "reader"}
        if self.case.startswith("viewer-"):
            required.update(("viewer", "ClearSceneTable", "ScatterSceneTable", "ProbeScene", "Geometry",
                             "Composite", "ClearGeometry", "ClearCompactWork", "AppendWork", "FinalizeWork"))
            if plan["observations"]["inspection"] == "detailed":
                required.update(("ClearFixedWork", "BuildFixedWork", "ClearWorkChecks", "ConsumeWork"))
        else:
            required.update(("graph", "composite") if self.case == "independent-graph" else ("clear",))
        if plan["conditions"]["backend"] == "d3d12":
            required.add("agility")
            if strict:
                required.add("debugLayer")
        missing = sorted(required - deployed.keys())
        if missing:
            self.ref["missing"].extend("replay.json#/deployment/" + key for key in missing)
            raise ValueError("Missing required deployment entries: " + ", ".join(missing))
        require(all(v["actualSha256"] == v["sha256"] and len(bytes.fromhex(v["sha256"])) == 32
                    for v in deployed.values()), "Deployment mismatch")
        self.conditions["deployment"] = {k: v["sha256"] for k, v in deployed.items()
                                         if k not in ("tool", "reader", "debugLayer")}
        selected = result["actual"]
        dev = selected["device"]
        self.conditions.update(device(dict(dev, configuration=selected["configuration"],
                                           binding=selected["binding"])))
        self.conditions["driver"] = dev.get("driver") or dev["backend"].get("driverVersion")
        expected = plan["conditions"]
        require(expected["backend"] == dev["backendKind"] and expected["binding"] == selected["binding"]
                and expected["configuration"] == selected["configuration"]
                and expected["adapter"] in (dev.get("uuid"), "luid:" + (dev.get("luid") or "")),
                "Wrong recorded device")
        self.conditions["executionPath"] = selected.get("profile") or dev["executionPath"]
        self.conditions["replayMode"] = recipe["mode"]
        self.ref["actual"] = selected
        self.ref["deployment"] = deployed
        validation = result["validation"]
        same(validation["status"], "passed" if strict else "not-checked", "validation request")
        backend = expected["backend"]
        settings = validation_settings(self.case, backend, strict)
        if self.case == "offscreen-clear":
            same(len(result["packages"]), 1, "clear package count")
            item = self.linked(result, "package", "offscreen-clear/1")
            if not item:
                return
            verdict, files = item
            receipt = self.clear(verdict, files)
            same(receipt["device"], dev, "clear device")
            same(receipt["loader"]["environment"], settings, "clear validation settings")
            same(validation, receipt["validation"], "clear validation")
            same(result["log"]["path"], "source/" + receipt["loader"]["log"], "clear log path")
            same(digest(files["native"]), result["log"]["sha256"], "clear host log")
            self.native_receipts(result, files["native"].decode(errors="replace"), False)
            same(receipt["build"]["sha256"], deployed["clear"]["sha256"], "clear host deployment")
        else:
            same(result["log"]["path"], "native.log", "native log path")
            text = self.file("native.log", result["log"]["sha256"], MAX_PAYLOAD_BYTES).decode(errors="replace")
            same(result["validationSettings"], settings, "validation settings")
            check_validation(backend, text, validation, strict=strict, clear=False)
            if self.case == "independent-graph":
                self.independent(result, text)
            elif self.case in ("viewer-courtyard", "viewer-measurement"):
                self.viewer(result, text, plan)
            else:
                raise ValueError("Unregistered replay case")
        self.ref["validation"] = validation
        self.conditions["validation"] = validation["mode"]

    def linked(self, result, name, profile):
        entry, = [e for e in result["packages"] if e["path"] == name]
        same(entry["profile"], profile, "required profile")
        try:
            root = self.root
            for component in name.split("/"):
                root = directory(root / component)
            locator, verdict, data = package(root, name, entry)
        except FileNotFoundError:
            self.ref["missing"].append(name)
            return None
        self.ref["packages"].append(locator)
        return verdict, data

    def clear(self, verdict, files):
        source = decode(files["receipt"])
        if self.ref["sourceType"] == "archive":
            self.conditions.update(device(source["device"]), input=digest(files["recipe"]),
                                   extent=[WIDTH, HEIGHT], configuration=source["build"]["configuration"],
                                   validation=verdict["validation"])
        else:
            same(digest(files["recipe"]), self.ref["declaredInput"], "clear input")
        for frame in verdict["frames"]:
            name = frame["step"]
            self.ref["steps"].append(dict(event=name, point=frame["point"], artifact=name))
            self.images[name] = (WIDTH, HEIGHT, 4, files[name][len(NPY):])
        if not verdict["pixelsPassed"]:
            self.content_errors["image"] = "Clear reference mismatch"
        self.topology = ["red", "cyan"]
        return source

    def native_receipts(self, result, text, graph):
        observed = dict(run=None, submissions=[])
        collect(text, observed, graph)
        for key in ("run", "actual", "hostConfiguration", "submissions"):
            same(observed[key], result[key], "native " + key)

    def independent(self, result, text):
        self.native_receipts(result, text, True)
        rows = result["submissions"]
        same(result["outputs"], dict(quadrants="submitted", clear="not-requested"), "output roles")
        same(len(result["packages"]), 4, "graph package count")
        snapshots = {}
        for step in ("quadrants", "clear"):
            for state in ("pending", "settled"):
                name = step + "-" + state
                item = self.linked(result, "exports/" + name, "execution-snapshot/1")
                if item:
                    same(item[0]["run"], result["run"], "graph Run")
                    snapshots[name] = item[0]
        self.ref["steps"] = rows
        if len(snapshots) == 4:
            verify_graphs(rows, snapshots.__getitem__, result["profiled"])
            self.topology = [(s["step"], s["role"]) for s in rows]
            self.conditions["profiled"] = result["profiled"]

    def viewer(self, result, text, plan):
        require(VIEWER, "Cannot verify Viewer replay without the Viewer receipt checks")
        import run_courtyard_capture as courtyard
        import viewer_receipts

        observed = dict(run=None, submissions=[])
        records = viewer_receipts.collect(text, observed)
        require(records[-1] == dict(event="complete", status="passed"), "Viewer did not complete")
        published = viewer_receipts.progress(records, observed, plan)
        for key in ("run", "actual", "attempts", "submissions"):
            same(observed[key], result[key], "Viewer " + key)
        same({k: result["progress"][k] for k in observed["progress"]}, observed["progress"], "progress")
        same(result["cutoff"], dict(self.ref["cutoff"], sequence=observed["progress"]["lastSequence"]),
             "recipe cutoff")
        self.ref.update(progress=result["progress"], attempts=result["attempts"])
        for attempt in published:
            self.ref["steps"].append(dict(step=attempt["step"], warmup=attempt["warmup"],
                                          publication=str(attempt["sequence"]),
                                          primary=attempt["primary"], output=attempt["output"]))
        self.topology = [(p["warmup"], p["step"], "offscreen") for p in published]
        params = plan["parameters"]
        self.conditions.update(shot=params["shot"], extent=params["extent"], capacity=params["capacity"],
                               inspection=plan["observations"]["inspection"])
        if self.case == "viewer-measurement":
            same(len(result["packages"]), 1, "measurement package count")
            item = self.linked(result, "measurement", "measurement-window/1")
            if item:
                verdict, data = item
                viewer_receipts.measurement(self.root / "measurement", records, observed, plan, published)
                same(result["progress"]["memberSetSha256"], verdict["memberSetSha256"], "frozen members")
                same(result["progress"]["historyCutoff"], verdict["cutoff"], "history cutoff")
                self.measured(verdict, data)
            return

        detailed = self.conditions["inspection"] == "detailed"
        args = SimpleNamespace(geometry_work=("detailed:" if detailed else "") + str(params["capacity"]),
                               work_budget=None, work_poll_interval=None)
        device_record, frames, work = courtyard.verify_offscreen_records(records, params["shot"], args)
        require(len(frames) == len(published) == len(work) == 2, "Wrong courtyard frame count")
        same(len(result["packages"]), 2 if detailed else 0, "Detailed package count")
        self.conditions["view"] = view(frames[0])
        for i, (frame, attempt) in enumerate(zip(frames, published)):
            event = params["publications"][i]
            self.ref["steps"][i].update(event=event, logRecord="courtyard-capture", ordinal=i,
                                        scene=attempt["scene"], revision=attempt["revision"], color=attempt["color"])
            same(view(frame), self.conditions["view"], "unchanged view")
            require(frame["repeat"] is bool(i) and frame["scene"] == attempt["scene"]
                    and frame["sceneRevision"] == attempt["revision"]
                    and frame["sceneSubmissionSequence"] == attempt["sequence"]
                    and frame["sceneSubmissionPoint"] == attempt["point"]
                    and frame["outputSubmissionPoint"] == attempt["output"]["point"]
                    and frame["colorRevision"] == attempt["color"], "Wrong scene or output")
            self.graphs[event + "/primary"] = frame["sceneGraph"]
            self.graphs[event + "/output"] = frame["outputGraph"]
            entry, = [w for w in work if w["sequence"] == attempt["sequence"]]
            self.work[event] = (entry, False)
            if detailed:
                name = "detailed-" + str(i + 1)
                self.ref["steps"][i]["package"] = name
                item = self.linked(result, name, "viewer-detailed/1")
                if item:
                    verdict, data = item
                    same(data["work"], entry, "Detailed delivery")
                    same(data["device"], device_record, "device")
                    same(data["shot"], params["shot"], "Detailed shot")
                    self.detailed(event, verdict, data)
        same(result["image"]["path"], "color.ppm", "color path")
        try:
            raw = self.file("color.ppm", result["image"]["sha256"], MAX_PAYLOAD_BYTES)
        except FileNotFoundError:
            self.ref["missing"].append("color.ppm")
        else:
            width, height = courtyard.EXTENT
            prefix = f"P6\n{width} {height}\n255\n".encode()
            require(raw.startswith(prefix) and len(raw) == len(prefix) + width * height * 3,
                    "Wrong Viewer image layout")
            self.images["composite"] = (width, height, 3, raw[len(prefix):])

    def detailed(self, event, verdict, data):
        work = data["work"]
        self.work[event] = (dict(work.get("evidence", work), capacity=work["capacity"]), True)
        if not verdict["success"]:
            self.content_errors[event] = verdict.get("contentError", verdict.get("error", "Producer rejection"))

    def measured(self, verdict, data):
        header = data["header"]
        workload = header["workload"]
        require(workload["event"] == "courtyard-benchmark", "Unsupported measurement workload")
        self.window = verdict
        self.conditions.update(device(header["device"]), view=view(workload), shot=workload["shot"],
                               extent=workload["extent"], capacity=workload["capacity"],
                               inspection=workload["inspection"].lower(), mode=header["mode"],
                               measurement={k: header[k] for k in
                                            ("warmup", "target", "anchor", "requireOutputTime", "deadlineMs",
                                             "requireSceneTime", "requireWork", "dictionary", "budgetBytes",
                                             "cpuClock", "collectionClock", "maxAttempts")})
        self.ref["window"] = {k: verdict[k] for k in ("members", "memberSetSha256", "cutoff", "stop")}
        self.ref["window"]["selector"] = "measurement.json#/members"
        missing = self.ref["window"]["missing"] = []
        standalone = not self.ref["steps"]
        # Operation orders this Run only. Keep the raw array index for locating missing evidence.
        ordered = sorted(enumerate(data["members"]), key=lambda item: int(item[1]["operation"]))
        for ordinal, (index, member) in enumerate(ordered, 1):
            if standalone:
                self.ref["steps"].append(dict(member=ordinal, operation=member["operation"],
                                              publication=member["sequence"], primary=member["sceneGraph"]["point"],
                                              output=member["outputGraph"]["point"]))
            for role in ("sceneGraph", "outputGraph", "work"):
                if member[role]["state"] != "available":
                    missing.append(dict(index=index, member=ordinal, operation=member["operation"],
                                        role=role, state=member[role]["state"]))
            w = member["work"]
            if w["state"] == "available":
                self.work[str(ordinal)] = (dict(requestedCount=w["requested"], effectiveCount=w["effective"],
                                                droppedCount=w["dropped"], overflow=w["overflow"],
                                                capacity=workload["capacity"]), False)
