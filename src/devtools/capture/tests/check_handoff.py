"""Exercise frozen Viewer measurements through both deployed archive readers."""

import hashlib
import json
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
from typing import NamedTuple
import unittest


RUN = 18014398509481987


def key(step, *, output=False, shared_ids=False, rejected=False):
    operation = RUN + 1 + 10 * step
    primary = (0, 0) if rejected else (operation + 1, operation + 2)
    composite = (operation + 5, operation + 6) if output else (0, 0)
    return tuple(map(str, (RUN, 1, operation, step, *primary, *(primary if shared_ids else composite))))


def digest(keys):
    rows = (",".join(row) + "\n" for row in keys)
    return hashlib.sha256("".join(rows).encode("ascii")).hexdigest()


class Plan(NamedTuple):
    keys: tuple
    cutoff: str
    missing: tuple = ()
    stop: str = "complete"
    anchor: str = "scene-submission"
    mode: str = "graph"
    target: int = 0


# Selection order and required gaps are fixed before the producer runs. The history
# holds two visible slots; evictions and delayed deliveries also advance its cursor.
SCENES = tuple(key(step) for step in range(1, 301))
VIEWS = tuple(key(step, output=step in (1, 3)) for step in range(1, 6))
PLANS = {
    "payload": Plan(SCENES[:2], "2", (2,)),
    "coverage": Plan(SCENES, "598", (2, 3)),
    "early": Plan(VIEWS, "10", (1,), "deadline"),
    "late": Plan(VIEWS, "12"),
    "output": Plan((key(2, shared_ids=True), key(3, output=True)), "4", stop="deadline",
                   anchor="output-submission"),
    "independent": Plan((key(1),), "1", anchor="independent-graph", mode="selected"),
    "changed": Plan((key(1, rejected=True), key(2, output=True)), "4", stop="configuration-changed",
                    anchor="operation", target=3),
    "stopped": Plan((), "4", stop="stopped", target=1),
    "fixed": Plan(SCENES, "601", (17,)),
    "substituted": Plan(SCENES[:16] + SCENES[17:] + (key(301),), "601"),
}


def member_keys(report):
    rows = sorted(report["members"], key=lambda row: int(row["operation"]))
    return tuple((r["run"], r["dictionary"], r["operation"], r["step"],
                  r["sceneGraph"]["graph"], r["sceneGraph"]["submission"],
                  r["outputGraph"]["graph"], r["outputGraph"]["submission"]) for r in rows)


class Handoff(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        # Keep only original bytes, never a path back to the producer's output.
        with tempfile.TemporaryDirectory() as directory:
            subprocess.run([PRODUCER, directory], cwd=directory, check=True, timeout=30)
            cls.sources = {name: (Path(directory) / (name + ".json")).read_bytes() for name in PLANS}

    def setUp(self):
        scratch = tempfile.TemporaryDirectory()
        self.addCleanup(scratch.cleanup)
        self.root = Path(scratch.name)
        self.tool = shutil.copy2(TOOL, self.root)

    def invoke(self, cwd, *command, status=0):
        result = subprocess.run(command, cwd=cwd, capture_output=True, timeout=30)
        self.assertEqual(result.returncode, status, (command, result.stdout, result.stderr))
        if status == 1:
            self.assertTrue(result.stderr, command)
            self.assertNotIn(b"Traceback", result.stderr)
        return result.stdout

    def read(self, package, status, *, structural=False):
        output = self.invoke(package.parent, sys.executable, "-I", "-B", "-S", "reader.pyz",
                             package.name, status=status)
        if status == 1:
            self.assertFalse(output, "invalid report produced a verdict")
            if structural:
                self.invoke(package.parent, self.tool, "inspect", package.name, status=1)
            return
        verdict = json.loads(output)
        # Process-local elapsed time is not part of the frozen verdict.
        del verdict["verifyUs"]
        text = self.invoke(package.parent, self.tool, "inspect", package.name).decode()
        self.assertIn("measurement-window/1", text)
        self.assertIn("statistics=unverified", text)
        self.assertRegex(text, rf"cutoff[^\n]*\b{verdict['cutoff']}\b")
        self.assertNotIn("pixels=", text)
        return verdict

    def archive(self, name):
        plan = PLANS[name]
        source = self.sources[name]
        report = json.loads(source)
        header = report["header"]
        self.assertEqual(member_keys(report), plan.keys)
        self.assertEqual((header["run"], header["dictionary"], header["cutoff"]),
                         (str(RUN), "1", plan.cutoff))
        self.assertEqual((header["requireSceneTime"], header["requireOutputTime"], header["requireWork"]),
                         (name not in ("changed", "output"), name == "output", False))
        missing = tuple(int(r["step"]) for r in report["members"]
                        if header["requireSceneTime"] and r["sceneGraph"]["state"] != "available")
        self.assertEqual(missing, plan.missing)
        self.assertEqual(report["summary"]["missingRequired"], len(plan.missing))

        package = self.root / name / "relocated window"
        package.parent.mkdir()
        shutil.copyfile(BUNDLE, package.parent / "reader.pyz")
        with tempfile.TemporaryDirectory(dir=self.root) as directory:
            path = Path(directory) / "original.json"
            path.write_bytes(source)
            self.invoke(directory, TOOL, "pack-measurement", path, "published")
            self.assertEqual(path.read_bytes(), source)
            (Path(directory) / "published").rename(package)
        self.assertEqual({p.name for p in package.iterdir()}, {"manifest.json", "measurement.json"})
        self.assertEqual((package / "measurement.json").read_bytes(), source)
        manifest = json.loads((package / "manifest.json").read_bytes())
        identity = dict(profile="measurement-window/1", packageId=manifest["packageId"],
                        run={"scope": "native", "id": str(RUN)}, cutoffDomain="history-position",
                        cutoff=plan.cutoff)
        window = dict(dictionary="1", host="fixture", mode=plan.mode, anchor=plan.anchor,
                      targetMembers=plan.target or len(plan.keys), members=len(plan.keys),
                      memberSetSha256=digest(plan.keys), stop=plan.stop)
        self.assertEqual(manifest, dict(
            format="origo.capture/1", **identity,
            evidence=[dict(id="window", target="measurement.window/1", artifact="report", **window)],
            artifacts=[dict(id="report", path="measurement.json", encoding="origo.measurement/3",
                            bytes=str(len(source)), sha256=hashlib.sha256(source).hexdigest())]))
        success = name in ("independent", "substituted")
        verdict = self.read(package, 0 if success else 3)
        self.assertEqual(verdict, {**identity, **window, **report["summary"]})
        self.assertIs(verdict["success"], success)
        return package, report, verdict

    def rewrite(self, package, report, *, members=None, cutoff=None):
        data = json.dumps(report, separators=(",", ":")).encode()
        (package / "measurement.json").write_bytes(data)
        entry = package / "manifest.json"
        manifest = json.loads(entry.read_bytes())
        artifact = manifest["artifacts"][0]
        artifact.update(bytes=str(len(data)), sha256=hashlib.sha256(data).hexdigest())
        if members is not None:
            manifest["evidence"][0]["memberSetSha256"] = digest(members)
        if cutoff is not None:
            manifest["cutoff"] = cutoff
        entry.write_bytes(json.dumps(manifest).encode())
        return artifact["sha256"]

    def corrupt(self, package, *cases, structural=False):
        original = self.sources[package.parent.name]
        for field, value in cases:
            with self.subTest(field=field):
                report = json.loads(original)
                node = report
                for part in field[:-1]:
                    node = node[part]
                node[field[-1]] = value
                # A stale digest must not mask a broken identity or reference.
                self.rewrite(package, report, members=member_keys(report) if structural else None)
                self.read(package, 1, structural=structural)

    def test_payload(self):
        package, report, verdict = self.archive("payload")
        row, failed = report["members"]
        self.assertEqual([d["type"] for d in report["header"]["definitions"]],
                         ["ticks", "uint64", "int64", "double", "bool"])
        self.assertEqual([c.get("value", c.get("unavailable")) for c in row["counters"]],
                         [str(2**64 - 1), "-7", 1.25, True, "overflow", "missing", str(-2**63)])
        self.assertEqual([s["parent"] for s in row["scopes"][1:]], [0, 0])
        self.assertEqual(row["scopes"][0]["self"], "24")
        self.assertEqual(verdict["cpuNs"]["max"], 49)
        self.assertEqual(row["hostTiming"]["profileDelivery"], {"calls": "2", "ns": "5"})
        self.assertEqual(failed["sceneGraph"]["failure"], "read-backend")
        self.assertTrue(failed["diagnostics"]["invalidNesting"])
        self.assertEqual(failed["diagnostics"]["droppedCounters"], "2")
        self.corrupt(package, (("members", 0, "run"), "1"), (("members", 1, "dictionary"), "2"),
                     (("header", "definitions"), []), (("members", 1, "configuration"), "2"),
                     (("members", 1, "operation"), row["operation"]),
                     (("members", 1, "sceneGraph", "graph"), row["sceneGraph"]["graph"]),
                     (("members", 1, "sceneGraph", "submission"), row["sceneGraph"]["submission"]),
                     structural=True)
        self.corrupt(package, (("header", "definitions", 2, "type"), "uint64"),
                     (("members", 0, "counters", 0, "value"), str(2**64)),
                     (("members", 0, "counters", 5, "value"), 0),
                     (("members", 0, "scopes", 0, "self"), "49"),
                     (("members", 1, "sceneGraph", "generation"), "1"),
                     (("members", 1, "sceneGraph", "ns"), 0))

    def test_coverage(self):
        package, report, verdict = self.archive("coverage")
        self.assertGreater(len(self.sources["coverage"]), 256 * 1024)
        self.assertEqual((verdict["sceneNs"]["count"], verdict["effectiveItems"]["count"],
                          verdict["sceneAndWork"], verdict["zeroWorkExcluded"],
                          verdict["sceneNsPerEffectiveItem"]["count"]), (298, 295, 294, 1, 293))
        self.assertEqual(verdict["outputNs"], {"count": 0})
        self.assertEqual(verdict["sceneNs"]["p50Operation"], key(151)[2])
        self.assertEqual(report["members"][8]["work"]["effective"], 0)
        self.corrupt(package, (("summary", "sceneAndWork"), 295),
                     (("summary", "sceneNs", "p50Operation"), key(150)[2]),
                     (("summary", "success"), True), (("members", 0, "work", "effective"), 2),
                     (("members", 2, "work", "effective"), 0))
        report["members"].reverse()
        changed = self.rewrite(package, report)
        self.assertNotEqual(changed, hashlib.sha256(self.sources["coverage"]).hexdigest())
        self.assertEqual(self.read(package, 3), verdict)

    def test_two_cutoffs(self):
        early, first, old = self.archive("early")
        entry = (early / "manifest.json").read_bytes()
        late, second, new = self.archive("late")
        self.assertEqual(old["memberSetSha256"], new["memberSetSha256"])
        self.assertNotEqual(old["packageId"], new["packageId"])
        self.assertEqual((old["pendingAtCutoff"], new["pendingAtCutoff"]), (2, 0))
        self.assertFalse(old["complete"])
        self.assertTrue(new["complete"])
        for report, verdict in ((first, old), (second, new)):
            a, b, c, rejected, invalid = report["members"]
            self.assertEqual(verdict["excluded"], 2)
            self.assertFalse(verdict["businessValid"])
            self.assertEqual(a["revision"], b["revision"])
            self.assertNotEqual(a["verticalFovRadians"], b["verticalFovRadians"])
            self.assertEqual(b["acquireSkip"], "not-ready")
            self.assertEqual(c["work"]["state"], "budget-full")
            self.assertEqual(c["presentation"], "out-of-date")
            self.assertEqual(rejected["outputGraph"]["attempt"], "rejected")
            self.assertEqual(invalid["work"]["state"], "failed-validation")
            self.assertTrue(invalid["work"]["evidence"])
            self.assertEqual(invalid["work"]["invalidWorkItems"], 1)
            waiting = "pending-at-cutoff" if report is first else "available"
            self.assertEqual([a["work"]["state"], a["sceneGraph"]["state"],
                              b["work"]["state"], b["sceneGraph"]["state"]],
                             ["available", waiting, waiting, "available"])
        self.assertEqual(self.read(early, 3), old)
        self.assertEqual((early / "measurement.json").read_bytes(), self.sources["early"])
        self.assertEqual((early / "manifest.json").read_bytes(), entry)
        self.corrupt(late, (("members", 4, "work", "state"), "available"))
        self.corrupt(early, (("members", 2, "sceneGraph", "page"), "1"),
                     (("summary", "pendingAtCutoff"), 0))

    def test_output(self):
        package, report, verdict = self.archive("output")
        self.assertEqual(verdict["memberSetSha256"],
                         "609649e9c7a0a5ebe12d8d5dbdc2a7be9cea45deed2ee4005cc2fb6e067a823e")
        self.assertEqual(report["header"]["failedAttempts"], 1)
        self.assertEqual(verdict["pendingAtCutoff"], 1)
        self.assertTrue(verdict["complete"] and verdict["businessValid"])
        self.assertEqual([r["presentation"] for r in report["members"]], ["suboptimal", "pending"])
        self.corrupt(package, (("members", 1, "producerPoint"), "1"), structural=True)

    def test_independent(self):
        package, report, verdict = self.archive("independent")
        self.assertEqual(verdict["memberSetSha256"],
                         "58887a28c7b4af88ef6667205d15868746508d11bf3a002e728ee17b8c8160ee")
        row, = report["members"]
        graph = row["sceneGraph"]
        self.assertEqual((row["scene"], graph["validBits"], graph["ticks"], graph["ns"]),
                         ("0", 8, ["251", "252", "2", "5"], 10))
        body, = graph["passes"]
        self.assertEqual((body["name"], body["occurrence"], body["ns"]), ("A", 1, 6))
        self.corrupt(package, (("members", 0, "sceneGraph", "ticks", 2), "3"))

    def test_partial_and_empty(self):
        package, report, verdict = self.archive("changed")
        self.assertEqual(verdict["excluded"], 1)
        self.assertEqual(report["members"][0]["attempt"], "rejected")
        # A shorter decimal operation must sort numerically before the 17-digit one.
        report["members"][0]["operation"] = "9"
        first, second = PLANS["changed"].keys
        keys = (first[:2] + ("9",) + first[3:], second)
        self.rewrite(package, report, members=keys)
        self.assertEqual(self.read(package, 3)["memberSetSha256"], digest(keys))
        _, _, empty = self.archive("stopped")
        self.assertEqual(empty["memberSetSha256"],
                         "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855")
        for field in ("cpuNs", "sceneNs", "outputNs", "effectiveItems", "sceneNsPerEffectiveItem"):
            self.assertEqual(empty[field], {"count": 0})

    def test_fixed_membership(self):
        package, original, verdict = self.archive("fixed")
        self.assertEqual(verdict["sceneNs"]["count"], 299)
        self.assertFalse(verdict["complete"])
        self.assertTrue(verdict["businessValid"])
        self.assertEqual(original["members"][16]["sceneGraph"]["failure"], "read-backend")
        # Use a real selection with the extra result, including the writer's new ranks.
        _, replacement, passed = self.archive("substituted")
        self.assertEqual(replacement["header"], original["header"])
        self.assertEqual(passed["sceneNs"]["count"], 300)
        self.assertEqual(passed["sceneNs"]["maxOperation"], key(301)[2])
        original["members"].append(replacement["members"][-1])
        self.rewrite(package, original)
        self.read(package, 1, structural=True)  # Extra member exceeds the frozen target.
        del original["members"][16]
        self.assertEqual(original["members"], replacement["members"])
        self.rewrite(package, original)
        self.read(package, 1, structural=True)  # Same count, different members.
        self.rewrite(package, original, members=PLANS["substituted"].keys)
        self.read(package, 1)  # Membership agrees, statistics still describe the missing result.
        self.rewrite(package, replacement, members=SCENES)
        self.read(package, 1, structural=True)  # Even corrected ranks cannot restore the old set.

        # A self-consistent rewrite passes both readers. Only the external plan catches it.
        self.rewrite(package, replacement, members=PLANS["substituted"].keys)
        forged = self.read(package, 0)
        self.assertNotEqual(forged["memberSetSha256"], digest(SCENES))
        actual = set(member_keys(json.loads((package / "measurement.json").read_bytes())))
        self.assertEqual(set(SCENES) - actual, {key(17)})
        self.assertEqual(actual - set(SCENES), {key(301)})

    def test_cutoff_binding(self):
        package, report, original = self.archive("early")
        report["header"]["cutoff"] = "12"
        self.rewrite(package, report)
        self.read(package, 1, structural=True)
        self.rewrite(package, report, cutoff="12")
        altered = self.read(package, 3)
        self.assertEqual(altered["memberSetSha256"], original["memberSetSha256"])
        self.assertNotEqual(altered["cutoff"], PLANS["early"].cutoff)


if __name__ == "__main__":
    TOOL, BUNDLE, PRODUCER = (Path(arg).resolve() for arg in sys.argv[1:])
    unittest.main(argv=sys.argv[:1], verbosity=2)
