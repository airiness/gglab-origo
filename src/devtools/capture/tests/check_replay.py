"""Exercise the public CLI in a relocated directory with no host executable or GPU."""

import hashlib
import json
from pathlib import Path
import subprocess
import sys
import tempfile


HERE = Path(__file__).resolve().parents[1]
RECIPES = HERE / "recipes"
CLEAR = HERE.parents[1] / "rhi/tests/recipes/red-cyan.json"
INPUTS = {"offscreen-clear": CLEAR, "independent-graph": RECIPES / "quadrants-clear.json",
          "viewer-courtyard": RECIPES / "reverse.json", "viewer-measurement": RECIPES / "overview.json"}
LUID = "luid:0100000000000000"
UUID = "01020304-0506-0708-090a-0b0c0d0e0f10"
COURTYARD = "viewer-courtyard"


def require(condition, message):
    if not condition:
        raise AssertionError(message)


def encode(value):
    return json.dumps(value, allow_nan=False).encode()


def digest(data):
    return hashlib.sha256(data).hexdigest()


def snapshot(root):
    return {p.name: digest(p.read_bytes()) if p.is_file() else None for p in root.iterdir()}


def changes(value, **fields):
    return dict(value, **fields)


def exercise(tool, root, viewer_example):
    def invoke(*args, expected=0):
        before = snapshot(root)
        result = subprocess.run([tool, *args], cwd=root, capture_output=True, timeout=10)
        require(snapshot(root) == before, "check created or rewrote files")
        require(result.returncode == expected, (args, result.stdout, result.stderr))
        if expected == 2:
            require(not result.stdout and b"Usage:" in result.stderr, result)
            return
        require(not result.stderr, result.stderr)
        return json.loads(result.stdout)

    invoke("check-recipe", "request", expected=2)
    invoke("check-recipe", "request", "input", "--command", "viewer", expected=2)
    registry = invoke("list-cases")
    require(registry["schema"] == "origo.replay-cases/1", registry)
    records = registry["cases"]
    cases = {r["template"]["case"]: r for r in records}
    require(set(cases) == set(INPUTS) and len(records) == len(INPUTS), cases)
    attempts = [0, 0]

    def check(recipe, data, env=None, rejected=None):
        paths = ["request.json", "input.json"]
        if env is not None:
            paths.extend(["--environment", "environment.json"])
        for name, value in (("request.json", recipe), ("input.json", data), ("environment.json", env)):
            path = root / name
            if value is None:
                if path.exists():
                    path.unlink()
            else:
                path.write_bytes(value if isinstance(value, bytes) else encode(value))
        report = invoke("check-recipe", *paths, expected=1 if rejected else 0)
        attempts[bool(rejected)] += 1
        require(report["schema"] == "origo.replay-check/1" and report["execution"] == "not-started", report)
        if rejected:
            require(report["status"] == "rejected" and "plan" not in report
                    and (report["code"], report["field"]) == rejected, (report, rejected))
            return
        require(report["status"] == "valid" and report["recipe"] == recipe
                and report["recipeSha256"] == digest((root / "request.json").read_bytes()), report)
        if env is None:
            require(report["environment"] == "not-checked" and "environmentSha256" not in report, report)
        else:
            require(report["environment"] == "matched-declaration"
                    and report["environmentSha256"] == digest(encode(env)), report)
        return report["plan"]

    # These counts refer to different progress domains. Composite is not a third primary.
    anchors = {"offscreen-clear": ("clear-submission", 2), "independent-graph": ("primary-submission", 2),
               COURTYARD: ("scene-publication", 2), "viewer-measurement": ("measurement-member", 300)}
    required = {"offscreen-clear": ["color-readback"],
                "independent-graph": ["color-readback", "graph-timing", "selected-pass-timing"],
                COURTYARD: ["color-readback", "graph-diagnostics", "work-statistics"],
                "viewer-measurement": ["work-statistics", "graph-timing", "pass-timing"]}
    for case, path in INPUTS.items():
        base = cases[case]["template"]
        require(cases[case]["inputName"] == path.name, case)
        data = path.read_bytes()
        domain, count = anchors[case]
        require(base["schema"] == "origo.replay/1" and base["caseVersion"] == 1 and
                base["inputSha256"] == digest(data) and base["mode"] == "original" and
                base["cutoff"] == {"domain": domain, "count": count}, base)
        require(cases[case]["capabilities"] == required[case], case)
        for backend, binding in (("vulkan", "VulkanMutableV1"), ("d3d12", "D3d12DirectV1")):
            conditions = dict(backend=backend, adapter=UUID if backend == "vulkan" else LUID,
                              configuration="Develop", binding="none" if case == "offscreen-clear" else binding,
                              fallback="none")
            request = changes(base, conditions=conditions)
            env = dict(schema="origo.replay-environment/1", conditions=conditions,
                       dependencies=base["dependencies"], capabilities=required[case])
            plan = check(request, data, env)
            require(plan == dict(parameters=json.loads(data), conditions=conditions,
                                 observations=base["observations"], capabilities=required[case]), plan)
            params = plan["parameters"]
            if case == "offscreen-clear":
                require([s["id"] for s in params["steps"]] == ["red", "cyan"], params)
            elif case == "independent-graph":
                require(params["operations"] == [{"primary": "Quadrants", "output": "Composite"},
                                                 {"primary": "Clear", "output": None}], params)
            elif case == "viewer-measurement":
                require(params["warmup"] == 2 and params["members"] == 300
                        and params["pollInterval"] == 1 and params["extent"] == [1920, 1080], params)
            else:
                require(params["publications"] == ["initial", "unchanged"] and params["capacity"] == 8
                        and params["shot"] == "reverse" and params["extent"] == [960, 720], params)
        check(changes(request, allow=["command"]), data, rejected=("unsupported-override", "allow"))
        check(request, data + b" ", rejected=("digest-mismatch", "inputSha256"))
        altered = changes(json.loads(data), command="run")
        check(changes(request, inputSha256=digest(encode(altered))), altered,
              rejected=("incompatible", "input"))

    conditions = dict(backend="vulkan", adapter=LUID, configuration="Develop",
                      binding="VulkanMutableV1", fallback="none")
    base = changes(cases[COURTYARD]["template"], conditions=conditions)
    example = changes(base, mode="diagnostic", allow=["capacity", "inspection"],
                      overrides={"inspection": "detailed"})
    if viewer_example:
        supplied = json.loads(viewer_example.read_bytes())
        require(supplied == example, "Viewer example differs from the registered diagnostic recipe")
        example = supplied
    data = INPUTS[COURTYARD].read_bytes()
    plan = check(example, data)
    require(plan["observations"] == dict(capture="color", graphs="scene-and-output", inspection="detailed")
            and plan["parameters"]["capacity"] == 8, plan)
    env = dict(schema="origo.replay-environment/1", conditions=conditions,
               dependencies=["viewer/1", "scene-shaders/1"], capabilities=required[COURTYARD])
    check(example, data, env, ("missing-capability", "work-detailed"))
    upgraded = changes(env, capabilities=env["capabilities"] + ["work-detailed"])
    require(check(example, data, upgraded) == plan, "declared capabilities changed the plan")

    # Vary one native path at a time. Include a non-BMP character even on East Asian code pages.
    def from_files(recipe, source, environment, expected=0):
        return invoke("check-recipe", recipe, source, "--environment", environment, expected=expected)

    files = dict(recipe=root / "request.json", source=root / "input.json", environment=root / "environment.json")
    control = from_files(**files)
    for role, original in files.items():
        moved = root / ("验证 🧪 " + original.name)
        moved.write_bytes(original.read_bytes())
        require(from_files(**{**files, role: moved}) == control, f"Path changed verdict for {role}")
    bad_env = root / "错误 🧪.json"
    bad_env.write_bytes(b"{")
    invalid = from_files(**changes(files, environment=bad_env), expected=1)
    require((invalid["code"], invalid["field"]) == ("invalid-json", "environment"), invalid)

    detailed = changes(base, observations=plan["observations"])
    check(detailed, data, env, ("missing-capability", "work-detailed"))
    for capacity in (0, 25):
        variant = changes(detailed, mode="variant", overrides={"capacity": capacity})
        plan = check(variant, data, upgraded)
        require(plan["parameters"] == changes(json.loads(data), capacity=capacity)
                and plan["observations"] == detailed["observations"], plan)
    release = changes(base, mode="variant", overrides={"configuration": "Release"})
    check(release, data, env, ("incompatible", "environment.conditions.configuration"))
    target = changes(conditions, configuration="Release")
    require(check(release, data, changes(env, conditions=target))["conditions"] == target, release)
    for field, bad in (("adapter", "luid:1000000000000000"), ("binding", "D3d12DirectV1"),
                       ("backend", "d3d12"), ("fallback", "auto")):
        check(base, data, changes(env, conditions=changes(conditions, **{field: bad})),
              ("incompatible", "environment.conditions." + field))
    check(base, data, changes(env, dependencies=["viewer/2", "scene-shaders/1"]),
          ("missing-dependency", "viewer/1"))
    check(base, data, changes(env, schema="environment/2"), ("unsupported-version", "environment.schema"))
    check(base, data, changes(env, capabilities=["color-readback"] * 2),
          ("invalid-name", "environment.capabilities"))
    check(base, data, changes(env, command="viewer"), ("unexpected-field", "environment"))

    def reject(code, field, **edits):
        check(changes(base, **edits), data, rejected=(code, field))

    reject("unsupported-version", "schema", schema="origo.replay/2")
    reject("unknown-case", "case", case="../viewer")
    reject("unknown-case", "case", case=1)
    for version in (True, 1.0, 2, "1"):
        reject("unsupported-version", "caseVersion", caseVersion=version)
    reject("unexpected-field", "recipe", command=["--window"])
    reject("unexpected-field", "recipe", inputPath="../input")
    reject("unexpected-field", "recipe", run="123")
    reject("unexpected-field", "conditions", conditions=changes(conditions, options=["--window"]))
    for key, value in (("start", "loaded"), ("criterion", "other/1"), ("dependencies", []),
                       ("observations", None), ("observations", {"capture": "color", "exec": "x"}),
                       ("cutoff", {"domain": "attempt", "count": 2})):
        reject("incompatible", key, **{key: value})
    reject("incompatible", "cutoff.count", cutoff=changes(base["cutoff"], count=2.0))
    for key, value, code in (("backend", "gl", "unsupported-backend"), ("adapter", "auto", "invalid-adapter"),
                             ("adapter", "luid:00", "invalid-adapter"), ("fallback", "auto", "unsupported-fallback"),
                             ("configuration", "nightly", "unsupported-configuration"),
                             ("binding", "none", "incompatible")):
        reject(code, "conditions." + key, conditions=changes(conditions, **{key: value}))
    reject("invalid-adapter", "conditions.adapter",
           conditions=changes(conditions, adapter=UUID, backend="d3d12", binding="D3d12DirectV1"))
    reject("invalid-name", "allow", allow=["capacity", "capacity"])
    reject("unsupported-mode", "mode", mode="execute")
    reject("mode-mismatch", "overrides", overrides={"capacity": 0})
    reject("mode-mismatch", "overrides", mode="diagnostic")
    reject("undeclared-override", "overrides", mode="variant", allow=[], overrides={"capacity": 0})
    reject("undeclared-override", "overrides", mode="variant", overrides={"path": "host"})
    for value in (8, 26, -1, True, 1.0, "0", 2**64):
        reject("invalid-override", "overrides.capacity", mode="variant", overrides={"capacity": value})
    reject("invalid-override", "overrides.capacity", mode="diagnostic", overrides={"capacity": 25})
    reject("invalid-override", "overrides.capacity", mode="diagnostic",
           overrides={"capacity": 25, "inspection": "detailed"})
    reject("invalid-override", "overrides.inspection", mode="variant", overrides={"inspection": "detailed"})
    reject("invalid-override", "overrides.inspection", mode="diagnostic", overrides={"inspection": "statistics"})
    reject("invalid-override", "overrides.configuration", mode="variant", overrides={"configuration": "Develop"})
    check({k: v for k, v in base.items() if k != "criterion"}, data,
          rejected=("missing-field", "recipe.criterion"))
    check(None, data, rejected=("missing-file", "recipe"))
    check(base, data, b"{", ("invalid-json", "environment"))
    check(base, data, changes(env, capabilities=["work-statistics", "color-readback"]),
          ("missing-capability", "graph-diagnostics"))
    check(base, None, rejected=("missing-file", "input"))
    check(base, bytes(256 * 1024 + 1), rejected=("invalid-file", "input"))
    check(base, INPUTS["independent-graph"].read_bytes(), rejected=("digest-mismatch", "inputSha256"))
    for malformed in (b'{"mode":"original",' + encode(base)[1:], encode(base) + b"\0",
                      b"[" * 33 + b"]" * 33, b"\xef\xbb\xbf" + encode(base)):
        check(malformed, data, rejected=("invalid-json", "recipe"))
    print(f"Verified {len(cases)} fixed cases, {attempts[0]} accepted and {attempts[1]} rejected recipes.")


if __name__ == "__main__":
    with tempfile.TemporaryDirectory() as directory:
        exercise(Path(sys.argv[1]).resolve(), Path(directory), Path(sys.argv[2]) if len(sys.argv) > 2 else None)
