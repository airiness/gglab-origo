"""Run CPU controls or pass --capture <run> for destructive tests of private copies only."""

import argparse
import contextlib
import csv
import io
import json
from pathlib import Path
import shutil
import struct
import subprocess
import sys
import tempfile
import unittest

import mesh_audit as audit
import mesh_evidence as evidence
from visibility_identity import Frame


ENABLED = """Validation Information: [ CURRENT-VALIDATION-ENABLED ] | MessageID = 0xfd7b2292
vkCreateInstance(): Current Validation Enabled:
  - Core Checks
  - Synchronization
  - Stateless Parameter
Objects: 1
"""


class Checks(unittest.TestCase):
    def test_diagnostics(self):
        good = struct.pack("<4I", 1, 0, 7, 2)
        for data in (struct.pack("<4I", 0, 0, 7, 2), struct.pack("<4I", 1, 1, 7, 2),
                     struct.pack("<4I", 1, 0, 7, 1), struct.pack("<4I", 1, 0, 6, 2)):
            evidence.reject(lambda: evidence.diagnostics(data, (2 << 32) + 7, True), "diagnostics")
            evidence.diagnostics(good, (2 << 32) + 7, True)

    def test_d3d_reports(self):
        probe = "ORIGO_D3D12_VALIDATION probe checked 0"
        warning = "ORIGO_D3D12_VALIDATION device allowed warning 820 clear mismatch"
        device = "ORIGO_D3D12_VALIDATION device checked 1"
        dxgi = "ORIGO_D3D12_VALIDATION dxgi checked 0"
        luid = "123456789abcdef0"
        checkpoint = "validation checkpoint device"
        start = [probe, "D3D12 adapter=fixture", "luid=" + luid,
                 "D3d12DirectV1 resources=256 samplers=8 storageBytes=4096 "
                 "storageAlignment=1 constantsBytes=65536 constantAlignment=256", checkpoint]
        end = ["sample point=3", warning, device, dxgi]

        def read(lines, complete=True):
            return evidence.device_log("\n".join(lines), "fixture", backend="d3d12",
                                       luid=luid, complete=complete)

        self.assertEqual(read(start, False)[1], 256)
        for bad in (start[1:] + end, start + end[:-1], start + [device] + end,
                    [*start[:2], "luid=8765432100000000", *start[3:]] + end,
                    start + [warning.replace("820", "821")] + end,
                    start + ["ORIGO_D3D12_VALIDATION device failed: message 1"] + end,
                    start + end + ["ORIGO_D3D12_VALIDATION dxgi failed: messages were dropped"],
                    start[1:] + [probe] + end, start + end + [ENABLED]):
            with self.assertRaises(ValueError):
                read(bad)
            read(start + end)
        evidence.reject(lambda: read(start[1:], False), "D3D12 validation")
        read(start, False)

    def test_actual_device(self):
        luid, uuid = "123456789abcdef0", "11111111-1111-1111-1111-111111111111"
        limits = (" resources=256 samplers=8 storageBytes=4096 storageAlignment=16 "
                  "constantsBytes=65536 constantAlignment=256\n"
                  "local=16,1,1 invocations=16 vertices=48 primitives=16 output=2432 shared=4 "
                  "grid=12,1,1 total=12\nvalidation checkpoint device")
        vk = ENABLED + f"fixture uuid={uuid}\nluid={luid}\nVulkanMutableV1" + limits
        dx = ("D3D12 sdk=12 loaded=12 core=C:/test/D3D12/D3D12Core.dll\n"
              "ORIGO_D3D12_VALIDATION probe checked 0\n"
              f"selected luid={luid}\nD3D12 adapter=fixture\nluid={luid}\nD3d12DirectV1" + limits)
        for log, backend, cases in (
                (vk, "vulkan", [(uuid, "2" * 36), ("luid=", "absent="), ("fixture", "other"),
                                ("Synchronization", "requested")]),
                (dx, "d3d12", [("loaded=12", "loaded=13"), ("D3D12/", "other/"),
                                ("D3D12 sdk=", "requested="), ("selected luid=", "other="),
                            ("selected luid=" + luid, "selected luid=" + "3" * 16), (luid, "0" * 16)])):
            inputs = dict(backend=backend, adapter="fixture", windows=True,
                          uuid=uuid if backend == "vulkan" else None,
                          luid=luid if backend == "d3d12" else None)
            for original, replacement in cases + [("local=", "validation checkpoint device\nlocal=")]:
                with self.assertRaises(ValueError):
                    evidence.actual_device(log.replace(original, replacement), inputs)
                self.assertEqual(evidence.actual_device(log, inputs)["luid"], luid)

    def test_mesh_limits(self):
        limits = ("local=16,1,1 invocations=16 vertices=48 primitives=16 output=2432 shared=4 "
                  "grid=12,1,1 total=12")
        for field in ("local=16", "invocations=16", "vertices=48", "primitives=16",
                      "output=2432", "shared=4", "grid=12", "total=12"):
            name, count = field.split("=")
            bad = limits.replace(field, f"{name}={int(count)-1}")
            evidence.reject(lambda: evidence.mesh_limits(bad), "mesh limits")
            evidence.mesh_limits(limits)

    def test_grid_planes(self):
        projection = (1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 0, -1, 0, 0, 0.1, 2)
        minimum, maximum = (-1.5, -1.375, 0), (1.3125, 1.5, 0)

        def maxima(x, lower=minimum):
            pose = (1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, x, 0, 0, 1)
            return evidence.grid_plane_maxima(projection, pose, lower, maximum)

        self.assertEqual(maxima(0), (3.3125, 3.375, 3.5, 3.5, 1.9))
        outside = (11.3125, 3.375, -4.5, 3.5, 1.9)
        self.assertEqual(maxima(8), outside)
        # Expanding only min X still encloses every vertex, but now passes all five planes.
        self.assertEqual(maxima(8, (-8, -1.375, 0)), (11.3125, 3.375, 2, 3.5, 1.9))
        self.assertEqual(maxima(8), outside)

    def test_indirect_allocation_bounds(self):
        frame = Frame("run", 12, 3, 9, 1, 7, ("graphics", 11))
        passes = {label: {audit.ARGS: audit.Access(i, 1, 5, audit.ARGS, 1, "-", 12,
                                                   audit.READ, audit.INDIRECT, 0)}
                  for i, label in enumerate((audit.DRAW, audit.MARK))}

        def check_both(allocation):
            # Mutate both records identically so equality cannot hide an invalid allocation.
            records = [dict(zip(audit.DRAWS.split(),
                                map(str, (i, i, 1, 5, 1, 0, 12, allocation, 11, 12, 3, 9, 7))))
                       for i in range(2)]
            audit.indirect(records, passes, frame)

        maximum = (1 << 64) - 1
        for invalid in (-1, 0, maximum, maximum+1):
            with self.assertRaisesRegex(ValueError, "invalid indirect allocation"):
                check_both(invalid)
            check_both(maximum-1)

    def test_enabled_settings(self):
        for reason, invalid in (
                ("validation layer", ""),
                ("validation layer", "VK_LOADER_LAYERS_ENABLE=VK_LAYER_KHRONOS_validation\n"
                                     "VK_KHRONOS_VALIDATION_VALIDATE_SYNC=true"),
                ("validation layer", ENABLED * 2),
                ("enabled settings", ENABLED.replace("Enabled:", "Requested:")),
                ("Core Checks", ENABLED.replace("Core Checks", "Thread Safety")),
                ("Synchronization", ENABLED.replace("- Synchronization", "request Synchronization")
                 + "- Synchronization\n"),
                ("validation failure", ENABLED + "Validation Warning: example"),
                ("validation failure", ENABLED + "Validation Error: example"),
                ("validation failure", ENABLED + "SYNC-HAZARD-READ-AFTER-WRITE"),
                ("validation failure", ENABLED + "VUID-invalid")):
            with self.subTest(reason=reason), self.assertRaisesRegex(ValueError, reason):
                audit.validation(invalid)
            audit.validation(ENABLED)

    def test_run_log(self):
        # Only this synthetic transcript exercises session and checkpoint boundaries.
        lines = ["mesh session " + "1" * 32 + " pid=27", ENABLED,
                 "fixture uuid=11111111-1111-1111-1111-111111111111",
                 "VulkanMutableV1 resources=256 samplers=8 storageBytes=4096 constantsBytes=65536 constantAlignment=256",
                 "validation checkpoint device",
                 "qualified indirect=(0,1,1) bytes=16384",
                 "qualified indirect=(1,1,1) bytes=16384",
                 "validation checkpoint probes", "frame direct", "mesh exit 0"]
        with tempfile.TemporaryDirectory() as tmp:
            run = Path(tmp) / "fixture"
            path = run.with_suffix(".validation.log")
            with self.assertRaisesRegex(ValueError, "missing validation log"):
                evidence.run_log(run)
            for i, replacement, message in (
                    (0, "", "missing session"),
                    (2, "requested adapter", "adapter"),
                    (3, "requested strategy", "strategy"),
                    (3, lines[3].replace("Alignment=256", "Alignment=64"), "constant alignment"),
                    (3, lines[3].replace("65536", "128"), "constant range"),
                    (4, "validation checkpoint probes", "qualification"),
                    (5, "", "qualification"),
                    (7, "", "qualification"),
                    (9, "mesh exit 1", "failed execution")):
                bad = list(lines)
                bad[i] = replacement
                path.write_text("\n".join(bad))
                with self.assertRaisesRegex(ValueError, message):
                    evidence.run_log(run)
                path.write_text("\n".join(lines))
                self.assertEqual(evidence.run_log(run)[0], ("1" * 32, "27"))

            prefix = ["mesh session " + "2" * 32 + " pid=23", "mesh exit 7"]
            for bad in (prefix + lines, [prefix[0]] + lines, lines + ["mesh exit 0"],
                        lines[:-1] + ["mesh exit 7", "mesh exit 0"], lines + ["extra"]):
                path.write_text("\n".join(bad))
                with self.assertRaisesRegex(ValueError, "session"):
                    evidence.run_log(run)
                path.write_text("\n".join(lines))
                self.assertEqual(evidence.run_log(run)[0], ("1" * 32, "27"))
            legacy = run.with_suffix(".log")
            path.unlink()
            original = [s for s in lines[1:-1] if not s.startswith("validation checkpoint")]
            legacy.write_text("\n".join(prefix + original))
            with self.assertRaisesRegex(ValueError, "session"):
                evidence.run_log(run)
            legacy.write_text("\n".join(original))
            self.assertIsNone(evidence.run_log(run)[0])

    def test_constant_view(self):
        for alignment in (256, 512, 65536):
            self.assertEqual(audit.view_size(alignment), alignment)
        for alignment, maximum in ((0, 65536), (64, 65536), (128, 65536), (384, 65536),
                                   (512, 256), (131072, 65536), (256, 131072)):
            with self.assertRaisesRegex(ValueError, "constant"):
                audit.view_size(alignment, maximum)

    def test_prior_readers(self):
        # The 16-byte placeholder takes the old counts slot, not the 192-byte list slot.
        first, _ = audit.prior_readers("full")
        self.assertNotIn("Mesh arguments", first)
        zero, _ = audit.prior_readers("zero")
        self.assertEqual(zero["Compact work"], "ShaderRead@Compute")
        after, _ = audit.prior_readers("restored")
        self.assertIsNone(after["Work counts"])
        self.assertEqual(after["Compact work"], "ShaderRead@Fragment|Mesh")
        self.assertEqual(after["Mesh arguments"], "IndirectArgumentRead@DrawIndirect")
        for case, table, expected in (("left", "instances", "Vertex|Fragment|Compute|Mesh"),
                                      ("reenabled", "instances", "Compute"),
                                      ("right-cyan", "materials", "Vertex|Fragment|Compute|Mesh"),
                                      ("right-green", "materials", "Fragment|Compute|Mesh")):
            prior, copies = audit.prior_readers(case)
            self.assertEqual(prior[table], "ShaderRead@" + expected)
            self.assertEqual(copies[table], "ShaderRead@Compute|Mesh")

    def test_overwrite(self):
        # Use different pass and resource numbers from either archive.
        access = audit.Access(3, 4, 21, "Mesh arguments", 0, "1", 12, 1, 5, 32)
        region = "r21 bytes[0,12)"
        edges = [f"h0 WAW {region} import 21 -> pass 3.4", f"h1 WAR {region} import 21 -> pass 3.4"]
        read = "IndirectArgumentRead@DrawIndirect"
        barriers = [f"barrier {region} before p3 {scope} -> ShaderReadWrite@Compute h0 h1"
                    for scope in (read, "ShaderReadWrite@Compute")]

        def verify(lines):
            audit.Synchronization(lines, [access]).overwrite(access, {"Mesh arguments": read})

        good = edges + barriers
        for bad in (edges, edges + barriers[:1], edges + barriers[1:], good + barriers[:1],
                    edges + [barriers[0]] * 2, [s.replace("h0 h1", "h1") for s in good],
                    [s.replace("import 21", "import 20") for s in good],
                    [s.replace("WAR", "RAW") for s in good],
                    [s.replace("before p3", "before p2") for s in good],
                    [s.replace(read, "ShaderRead@Mesh") for s in good],
                    [s.replace("bytes[0,12)", "bytes[0,8)") for s in good]):
            with self.assertRaisesRegex(ValueError, "overwrite|hazard|barrier"):
                verify(bad)
            verify(good)

    def test_runner(self):
        # A failed confirmation must close the pipe before the child reaches the next stage.
        program = """
import sys
print(sys.argv[1])
for phase in ('device', 'probes'):
    print('validation checkpoint', phase, flush=True)
    if sys.stdin.readline().strip() != phase:
        sys.exit(2)
    print('accepted', phase)
print(sys.argv[2])
sys.exit(int(sys.argv[3]))
"""
        with tempfile.TemporaryDirectory() as tmp, contextlib.redirect_stdout(io.StringIO()):
            def run(name, report=ENABLED, tail="", status=0):
                path = Path(tmp) / name
                evidence.run_checked([sys.executable, "-B", "-c", program, report, tail, str(status)],
                                     None, path, lambda phase, log: audit.validation(log))
                return path.read_text()

            for name, report, tail, code, reason in (
                    ("absent", "", "", 0, "validation layer"),
                    ("sync", ENABLED.replace("Synchronization", "Other"), "", 0, "Synchronization"),
                    ("error", ENABLED, "Validation Error: example", 0, "validation failure"),
                    ("failed", ENABLED, "", 7, "subprocess failed")):
                with self.assertRaisesRegex(ValueError, reason):
                    run(name, report, tail, code)
                log = (Path(tmp) / name).read_text()
                self.assertIn("mesh exit", log)
                if name in ("absent", "sync"):
                    self.assertNotIn("accepted device", log)
                self.assertIn("accepted probes", run(name + "-restored"))

    def test_view(self):
        a = audit.Access(6, 11, 11, "Mesh groups", 2, "-", 192, 0, 3, 128)
        good = dict(zip(audit.INPUTS.split(),
                        "6 6 1 2 groups 11 11 2 - Mesh_groups 2 0 192 16 0 3 128".split()))
        good["name"] = "Mesh groups"
        for key, bad in (("size", "176"), ("input", "1"), ("stride", "8"),
                         ("stage", "16"), ("value_or_access", "10")):
            with self.assertRaisesRegex(ValueError, "binding"):
                audit.check_binding(dict(good, **{key: bad}), a, "groups")
            audit.check_binding(good, a, "groups")

    def test_visibility_edge(self):
        write = audit.Access(6, 0, 16, "Visibility", 0, "1", 16384, 1, 0, 0)
        read = audit.Access(7, 11, 16, "Visibility", 1, "-", 16384, 0, 2, 16)
        region = "r16 color mip[0,1) layer[0,1)"
        good = (f"h0 RAW {region} pass 6.0 -> pass 7.11\n"
                f"h1 layout {region} pass 6.0 -> pass 7.11\n"
                f"barrier {region} before p7 ColorAttachment -> ShaderReadOnly "
                "ColorAttachmentWrite@ColorAttachmentOutput -> ShaderRead@Fragment h0 h1")

        def verify(text):
            sync = audit.Synchronization(text.splitlines(), [write, read])
            sync.sampled(write, "pass 7.11", "before p7")

        for key, bad in (("h0 h1", "h1"), ("h0 h1", "h0"), ("layer[0", "layer[1"),
                         ("pass 7.11", "pass 7.10"), ("ShaderReadOnly", "CopySource"),
                         ("ColorAttachmentWrite@", "ShaderRead@"), ("@Fragment", "@Mesh")):
            with self.assertRaisesRegex(ValueError, "barrier|hazard"):
                verify(good.replace(key, bad))
            verify(good)


def mutate(directory, file, select, changes):
    path = directory / file
    with path.open(encoding="utf-8", newline="") as stream:
        records = list(csv.reader(stream, delimiter="\t"))
    columns = records[0]
    chosen, = [r for r in records[1:] if all(r[columns.index(k)] == v for k, v in select.items())]
    if changes is None:
        records.remove(chosen)
    else:
        for key, value in changes.items():
            chosen[columns.index(key)] = value
    with path.open("w", encoding="utf-8", newline="") as stream:
        csv.writer(stream, delimiter="\t").writerows(records)


def history_controls(run, alignment, *, scripted=False):
    """Change only a copy of the sync dump, then re-read the restored frame."""
    def inspect(d):
        row, = audit.rows(d / "frame.tsv", audit.FRAME)
        r = {key: int(value) for key, value in row.items()}
        frame = Frame(run.name, r["scene"], r["publication"], r["revision"], 1,
                      r["execution"], ("graphics", r["point"]))
        capacity, _, enabled = audit.CASES[d.name]
        audit.audit(d, frame, capacity, bool(capacity and enabled), alignment)

    cases = [("restored", "Mesh arguments"), ("restored", "Work counts"),
             ("left", "instances"), ("left", "Mesh groups"), ("zero", "Compact work")]
    if scripted:
        for name in audit.CASES:
            inspect(run / name)
        cases.extend([("right-cyan", "materials"), ("right-green", "materials")])
    for case, name in cases:
        with tempfile.TemporaryDirectory() as tmp:
            folder = shutil.copytree(run / case, Path(tmp) / case)
            inspect(folder)
            graph = audit.rows(folder / "graph.tsv", audit.GRAPH)
            first, = [r for r in graph if r["buffer"] == name and r["output"] == "1"]
            path = folder / "sync.txt"
            original = path.read_bytes()
            lines = path.read_text().splitlines()
            prefix = (f"barrier r{first['resource']} bytes[0,{first['size']}) "
                      f"before p{first['pass']} ")
            selected = [i for i, s in enumerate(lines) if s.startswith(prefix)]
            audit.check(len(selected) == (1 if name == "Work counts" else 2), "control scopes")

            def reject(change, data):
                audit.check(data != original, "unchanged sync control")
                path.write_bytes(data)
                evidence.reject(lambda: inspect(folder), "overwrite")
                path.write_bytes(original)
                inspect(folder)
                print("rejected and restored", case, name, change)

            def encode(records):
                return ("\n".join(records) + "\n").encode()

            for i in selected:
                reject("delete " + lines[i].split(" -> ")[0].split()[-1],
                       encode(lines[:i] + lines[i+1:]))
            # Keep indices and resource identity valid while breaking one hazard
            # association at a time. A scatter also has a RAW dependency.
            linked = lines[selected[0]].split(" -> ")[1].split()[1:]
            for link in linked:
                i = next(i for i, s in enumerate(lines) if s.startswith(link + " "))
                wrong = lines.copy()
                kind = lines[i].split()[1]
                wrong[i] = lines[i].replace(" " + kind + " ", " visibility ", 1)
                reject("replace " + kind, encode(wrong))
                wrong = lines.copy()
                wrong[selected[0]] = lines[selected[0]].replace(" " + link, "")
                if len(linked) > 1:
                    reject("unlink " + kind, encode(wrong))
            if len(selected) > 1:
                reject("delete both", encode([s for i, s in enumerate(lines) if i not in selected]))
            i = selected[0]
            for field, replacement in ((" -> ShaderReadWrite@Compute", " -> ShaderRead@Compute"),
                                       ("IndirectArgumentRead@DrawIndirect", "ShaderRead@Mesh"),
                                       ("Vertex|", "")):
                if field in lines[i]:
                    changed = lines.copy()
                    changed[i] = changed[i].replace(field, replacement)
                    reject(field, encode(changed))
            if case in audit.EDIT:
                other = next(key for key in audit.EDIT if key != case)
                reject("foreign sync " + other, (run / other / "sync.txt").read_bytes())


def marker_controls(run, alignment, *, scripted=False):
    """Audit captured commands even on a scripted device. Only real runs carry marker pixels."""
    root = run / "markers"

    def inspect(d):
        row, = audit.rows(d / "frame.tsv", audit.FRAME)
        receipt = {k: int(v) for k, v in row.items()}
        frame = Frame(run.name, receipt["scene"], receipt["publication"], receipt["revision"],
                      1, receipt["execution"], ("graphics", receipt["point"]))
        capacity, _, enabled = audit.CASES[d.name]
        if scripted:
            audit.audit(d, frame, capacity, bool(capacity and enabled), alignment, marked=True)
        else:
            with contextlib.redirect_stdout(io.StringIO()):
                evidence.inspect(d, receipt, frame, alignment, marked=True)

    def reject(case, fault, expected):
        with tempfile.TemporaryDirectory() as tmp:
            d = shutil.copytree(root / case, Path(tmp) / run.name / "markers" / case)
            inspect(d)
            fault(d)
            evidence.reject(lambda: inspect(d), expected)
        inspect(root / case)
        print("marker rejected and restored", case, expected)

    for case in audit.MARKER_CASES[1:]:
        inspect(root / case)
    first, second = audit.rows(root / "full/draws.tsv", audit.DRAWS)
    select = {"pass": second["pass"]}
    for key in ("pass", "command", "access", "resource", "version", "offset", "size", "allocation",
                "point", "scene", "publication", "revision", "execution"):
        change = {key: str(int(second[key]) + 1)}
        reject("full", lambda d: mutate(d, "draws.tsv", select, change), "indirect source")
    for record in (first, second):
        reject("full", lambda d: mutate(d, "draws.tsv", {"pass": record["pass"]}, None),
               "indirect command count")
    for field, change in (("groups", {"size": "176"}), ("items", {"stride": "8"}),
                          ("indirect", {"offset": "4"}), ("header", {"value_or_access": "3"})):
        reject("full", lambda d: mutate(d, "bindings.tsv", dict(select, field=field), change),
               "binding")
    reject("full", lambda d: mutate(d, "bindings.tsv",
           dict(select, field="access", value_or_access=second["access"]), None), "missing consumption")

    def duplicate(d):
        path = d / "draws.tsv"
        with path.open("a") as stream:
            stream.write("\t".join(second.values()) + "\n")

    for case in ("full", "empty", "zero", "disabled"):
        reject(case, duplicate, "indirect command count")

    def wrong_edge(d):
        path = d / "sync.txt"
        incoming = f" -> pass {second['pass']}.{second['access']}"
        lines = path.read_text().splitlines()
        index, = [i for i, line in enumerate(lines) if line.endswith(incoming)]
        lines[index] = lines[index].replace(" RAW ", " WAR ")
        path.write_text("\n".join(lines) + "\n")

    reject("full", wrong_edge, "missing Mesh arguments hazard")
    if scripted:
        return
    for name in ("arguments.bin", "markers.rgba"):
        reject("full", lambda d: mutate(d, "sources.tsv", {"file": name}, {"point": "0"}),
               "foreign submission")
        reject("full", lambda d: mutate(d, "sources.tsv", {"file": name}, {"version": "0"}),
               "source or size")
    for name in ("zero", "disabled"):
        reject(name, lambda d: (d / "markers.rgba").write_bytes(bytes(64 * 64 * 4)),
               "unexpected or missing raw file")

    # Remove a group that has no pixel in the ordinary visibility target of the same submission.
    vb = (root / "full/visibility.rgba").read_bytes()
    present = {word >> 7 for word, in struct.iter_unpack("<I", vb) if word != 0xffffffff}
    missing = min(set(range(12)) - present)
    width = 64 * 4
    image = (root / "full/markers.rgba").read_bytes()
    start = missing * width
    for fault in (image[:start] + bytes(width) + image[start+width:],
                  image[:width] + image[:width] + image[2*width:],
                  image[width:2*width] + image[:width] + image[2*width:],
                  image[:20] + bytes([image[20] ^ 1]) + image[21:]):
        reject("full", lambda d: (d / "markers.rgba").write_bytes(fault), "marker row")
    for case in ("cut", "empty"):
        reject(case, lambda d: (d / "markers.rgba").write_bytes(
            (root / case / "markers.rgba").read_bytes()[:-1] + b"\x01"), "marker tail")
    reject("restored", lambda d: (d / "markers.rgba").write_bytes(image), "marker row")


def mixed_controls(run, alignment, *, scripted=False):
    """Separate command and source mutations from the independent pixel oracle."""
    root = run / "mixed"

    def inspect(folder, marked):
        row, = audit.rows(folder / "frame.tsv", audit.FRAME)
        data = {k: int(v) for k, v in row.items()}
        frame = Frame(run.name, data["scene"], data["publication"], data["revision"], 1,
                      data["execution"], ("graphics", data["point"]))
        capacity = audit.MIXED_CASES[folder.name]
        draw = bool(capacity and folder.name != "disabled")
        audit.check(data["capacity"] == capacity and data["indirect"] == int(draw) and
                    not data["direct"] and frame.execution > 0, "mixed path")
        if scripted:
            audit.audit(folder, frame, capacity, draw, alignment, marked=marked, mixed=True)
        else:
            with contextlib.redirect_stdout(io.StringIO()):
                evidence.inspect_mixed(folder, frame, alignment, marked)

    for marked in (False, True):
        parent = root / "markers" if marked else root
        for name in audit.MIXED_CASES:
            inspect(parent / name, marked)

        def reject(name, fault, expected):
            with tempfile.TemporaryDirectory() as tmp:
                copy = shutil.copytree(parent / name, Path(tmp) / run.name / parent.relative_to(run) / name)
                inspect(copy, marked)
                fault(copy)
                evidence.reject(lambda: inspect(copy, marked), expected)
            inspect(parent / name, marked)
            print("mixed rejected and restored", marked, name, expected)

        def allocation(folder):
            for row in audit.rows(folder / "draws.tsv", audit.DRAWS):
                mutate(folder, "draws.tsv", {"pass": row["pass"]}, {"allocation": str((1 << 64)-1)})

        reject("full", allocation, "invalid indirect allocation")
        target = "9" if marked else "6"
        reject("two", lambda d: mutate(d, "bindings.tsv", {"pass": target, "field": "groups"},
                                       {"size": "64"}), "binding")
        reject("one", lambda d: mutate(d, "bindings.tsv", {"pass": target, "field": "groupCapacity"},
                                       {"value_or_access": "1"}), "scalar")
        reject("restored", lambda d: mutate(d, "draws.tsv", {"pass": target}, {"point": "1"}),
               "indirect source")
        reject("empty", lambda d: mutate(d, "draws.tsv", {"pass": "7"}, None), "command count")
        if scripted:
            continue

        def replace_float(folder, name, offset, value):
            path = folder / name
            raw = bytearray(path.read_bytes())
            audit.check(struct.unpack_from("<f", raw, offset)[0] != value, "unchanged control")
            struct.pack_into("<f", raw, offset, value)
            path.write_bytes(raw)

        # The first edit changes the culling decision. The other five still reject
        # the box, so the exact six frozen coordinates must also be checked.
        for offset, value in ((16, -8), (20, -2), (24, -1), (32, 2), (36, 2), (40, 1)):
            reject("empty", lambda d: replace_float(d, "geometries.bin", offset, value), "grid bounds")
        reject("one", lambda d: replace_float(d, "geometries.bin", 16, -8), "grid bounds")
        reject("empty", lambda d: replace_float(d, "instances.bin", 16 + 12 * 4, 0), "grid transform")
        reject("empty", lambda d: replace_float(d, "worldToClip.bin", 15 * 4, 8), "mixed camera")
        reject("one", lambda d: mutate(d, "sources.tsv", {"file": "groups.bin"}, {"size": "16"}),
               "source or size")
        reject("two", lambda d: (d / "arguments.bin").write_bytes(struct.pack("<3I", 2, 1, 1)),
               "mixed indirect groups")
        reject("full", lambda d: (d / "groups.bin").write_bytes((parent / "two/groups.bin").read_bytes()),
               "group")

        def edit_last_section(folder):
            path = folder / "geometryData.bin"
            raw = bytearray(path.read_bytes())
            _, base, *_, ranges = struct.unpack_from("<8I", raw)
            struct.pack_into("<I", raw, base + ranges + 16, 33)
            path.write_bytes(raw)

        reject("one", edit_last_section, "grid sections")
        if marked:
            reject("restored", lambda d: (d / "markers.rgba").write_bytes(
                (parent / "full/markers.rgba").read_bytes()), "marker row")


def dynamic_controls(run, alignment, *, scripted=False):
    """Use real pass declarations for recording controls and actual bytes only for captures."""
    def inspect(folder, marked):
        row, = audit.rows(folder / "frame.tsv", audit.FRAME)
        data = {k: int(v) for k, v in row.items()}
        capacity = audit.DYNAMIC_CASES[folder.name]
        frame = Frame(run.name, data["scene"], data["publication"], data["revision"], 1,
                      data["execution"], ("graphics", data["point"]))
        audit.check(data["capacity"] == capacity and data["indirect"] == int(bool(capacity))
                    and not data["direct"] and frame.execution > 0, "dynamic path")
        if scripted:
            audit.audit(folder, frame, capacity, bool(capacity), alignment, marked=marked, dynamic=True)
        else:
            with contextlib.redirect_stdout(io.StringIO()):
                evidence.inspect_mixed(folder, frame, alignment, marked, dynamic=True)

    for marked in (False, True):
        root = run / "dynamic"
        if marked:
            root /= "markers"
        for name in audit.DYNAMIC_CASES:
            inspect(root / name, marked)

        def reject(name, fault, reason):
            with tempfile.TemporaryDirectory() as tmp:
                copy = shutil.copytree(root / name, Path(tmp) / run.name / root.relative_to(run) / name)
                inspect(copy, marked)
                fault(copy)
                evidence.reject(lambda: inspect(copy, marked), reason)
            inspect(root / name, marked)
            print("dynamic rejected and restored", marked, name, reason)

        def remove_copy(folder):
            path = folder / "sync.txt"
            lines = path.read_text().splitlines(keepends=True)
            line, = [s for s in lines if "before observation 2 " in s]
            path.write_text("".join(s for s in lines if s != line))

        reject("fallback", remove_copy, "barrier Work diagnostics")
        for name, file, fields, change, reason in (
                ("rejected", "graph.tsv", {"name": "Append work", "buffer": "Work diagnostics"},
                 {"output": "1"}, "version"),
                ("swap", "bindings.tsv", {"pass": "2", "field": "access", "name": "geometries"}, {"size": "48"}, "binding"),
                ("red", "bindings.tsv", {"pass": "2", "field": "access", "name": "material maps"}, {"input": "0"}, "binding"),
                ("cyan", "bindings.tsv", {"pass": "2", "field": "access", "name": "materials"}, {"input": "0"}, "binding"),
                ("fallback", "bindings.tsv", {"pass": "2", "field": "access", "name": "Work diagnostics"}, None, "consumption"),
                ("outside", "draws.tsv", {"pass": "6"}, None, "command count")):
            reject(name, lambda d: mutate(d, file, fields, change), reason)
        if scripted:
            continue
        def use_original_indices(folder):
            # Restore G0 indices in G1, preserving both handles and every recorded output.
            path = folder / "geometryData.bin"
            data = bytearray(path.read_bytes())

            def indices(slot):
                _, base, _, _, _, offset, _, _ = struct.unpack_from("<8I", data, 32 * slot)
                return slice(base + offset, base + offset + 36 * 3 * 4)

            original, alternate = indices(0), indices(1)
            audit.check(data[original] != data[alternate], "grid index substitution")
            data[alternate] = data[original]
            path.write_bytes(data)

        def remove_shear(folder):
            path = folder / "instances.bin"
            data = bytearray(path.read_bytes())
            # One instance record header then column 2, row 0 of its column-major transform.
            struct.pack_into("<f", data, 16 + 2 * 16, 0)
            path.write_bytes(data)

        reject("swap", use_original_indices, "grid indices")
        reject("fallback", remove_shear, "grid transform")
        for change, reason in ((None, "missing capture"), ({"version": "1"}, "source"),
                               ({"size": "12"}, "source"), ({"boundary": "0"}, "boundary"),
                               ({"point": "0"}, "foreign submission")):
            reject("fallback", lambda d: mutate(d, "sources.tsv", {"file": "diagnostics.bin"}, change),
                   reason)
        for name, previous, key, reason in (
                ("fallback", "outside", "diagnostics.bin", "diagnostics"),
                ("fallback", "outside", "instances.bin", "grid transform"),
                ("swap", "full", "instances.bin", "grid instance"),
                ("red", "swap", "materialMaps.bin", "grid material map"),
                ("cyan", "default", "materials.bin", "material"),
                ("moved", "full", "worldToClip.bin", "mixed camera"),
                ("outside", "fallback", "arguments.bin", "indirect groups")):
            reject(name, lambda d: (d / key).write_bytes((root / previous / key).read_bytes()), reason)
        if marked:
            reject("fallback", lambda d: (d / "markers.rgba").write_bytes(bytes(64 * 64 * 4)),
                   "marker row")


def runtime_controls(manifest, root):
    """Exercise explicit installation matching on a CPU-only validation transcript."""
    exe, _, _, hashes = evidence.deployment(manifest, "d3d12")
    installed = exe.parent / "D3D12" / "D3D12Core.dll"
    other = root / "other" / "D3D12" / installed.name
    other.parent.mkdir(parents=True)
    shutil.copyfile(installed, other)
    audit.check(not installed.samefile(other) and other.read_bytes() == installed.read_bytes(),
                "runtime negative control")
    output = root / "fixture"
    luid = "123456789abcdef0"
    inputs = dict(backend="d3d12", adapter="fixture", windows=True, run=output.name,
                  hashes=hashes, luid=luid, uuid=None)

    def log(core):
        text = (f"mesh session {'1' * 32} pid=1\nmesh inputs {json.dumps(inputs)}\n"
                f"D3D12 sdk=12 loaded=12 core={core}\nORIGO_D3D12_VALIDATION probe checked 0\n"
                f"selected luid={luid}\nD3D12 adapter=fixture\nluid={luid}\n"
                "D3d12DirectV1 resources=256 samplers=8 storageBytes=4096 storageAlignment=1 "
                "constantsBytes=65536 constantAlignment=256\n"
                "local=16,1,1 invocations=16 vertices=48 primitives=16 output=2432 shared=4 "
                "grid=12,1,1 total=12\nvalidation checkpoint device\nsample point=3\n"
                "ORIGO_D3D12_VALIDATION device checked 0\nORIGO_D3D12_VALIDATION dxgi checked 0\n"
                "mesh exit 0\n")
        (root / "fixture.validation.log").write_text(text, encoding="utf-8")

    log(other)
    evidence.run_identity(output)  # A relocated archive does not require a live installation.
    evidence.reject(lambda: evidence.run_identity(output, installation=manifest), "D3D12 deployment")
    log(installed)
    evidence.run_identity(output, installation=manifest)
    print("Rejected same bytes in another D3D12 runtime file and restored")


def directory_controls(manifest, code, deployed, stamp):
    """Change ShaderKey words without changing the program ID or breaking the digest pair."""
    good = code.read_bytes()
    original = stamp.read_bytes()
    # ResolveVisibility is a v1 vertex/fragment program. Exercise each packaged profile.
    count = struct.unpack_from("<I", good, 48)[0]
    offsets = [60 + 60 * i for i in range(count)]
    profiles = {struct.unpack_from("<I", good, offset)[0] for offset in offsets}
    for profile in profiles:
        selected = [offset for offset in offsets if struct.unpack_from("<I", good, offset)[0] == profile]
        audit.check(len(selected) == 2, "resolve stages")
        for field, fmt in ((0, "I"), (4, "I"), (8, "Q"), (16, "I")):
            wrong = bytearray(good)
            for offset in selected:
                value, = struct.unpack_from("<" + fmt, good, offset + field)
                struct.pack_into("<" + fmt, wrong, offset + field, value + 1)
            for path in (code, deployed):
                path.write_bytes(wrong)
            stamp.write_text(evidence.digest(wrong), encoding="ascii")
            evidence.reject(lambda: evidence.preflight(manifest), "program directory")
    for path in (code, deployed):
        path.write_bytes(good)
    stamp.write_bytes(original)
    # Both table shaders include default, Geometry, Material and MaterialMap specializations.
    evidence.preflight(manifest, backend="d3d12" if 2 in profiles else "vulkan")
    print("Rejected profile, binding, variant and stage changes. Restored profiles", sorted(profiles))


def installation_controls(manifest):
    """Substitute inputs only in a private copy. Keep the registered build untouched."""
    manifest = manifest.absolute()
    origin = manifest.with_name(manifest.name + ".origin")
    filename, exe, directory, config, multi = origin.read_text(encoding="utf-8").splitlines()
    render = Path(directory).parent
    _, paths = evidence.program_roots(manifest)
    with tempfile.TemporaryDirectory() as temp:
        root = Path(temp).resolve()
        local = root / Path(filename).relative_to(render)
        local.parent.mkdir(parents=True)
        local.with_name(origin.name).write_text("\n".join(
            [str(local), exe, str(root / Path(directory).name), config, multi]) + "\n", encoding="utf-8")
        inputs = [exe]
        for source in paths:
            target = root / source.relative_to(render)
            target.mkdir(parents=True)
            for path in source.iterdir():
                if path.suffix in (".orsc", ".sha256", ".h"):
                    shutil.copyfile(path, target / path.name)
            inputs.append(str(target))
        local.write_text("\n".join(inputs), encoding="utf-8")
        good = evidence.preflight(local)[3]
        audit.check(good == evidence.preflight(manifest)[3], "private program inventory")

        other = shutil.copytree(inputs[2], root / "other" / "SceneShaders")
        local.write_text("\n".join([*inputs[:2], str(other), *inputs[3:]]), encoding="utf-8")
        evidence.reject(lambda: evidence.preflight(local), "foreign installation")
        local.write_text("\n".join(inputs), encoding="utf-8")
        audit.check(good == evidence.preflight(local)[3], "root recovery")

        # Even matching producer, stamp and deployment cannot turn another ORSC into this program.
        name = "ResolveVisibility"
        code, deployed = [Path(p) / (name + ".orsc") for p in inputs[1:3]]
        stamp = Path(inputs[3]) / (name + ".sha256")
        header = code.with_suffix(".h")
        original = {p: p.read_bytes() for p in (code, deployed, stamp, header)}
        wrong = code.with_name("MeshVisibility.orsc").read_bytes()
        deployed.write_bytes(wrong)
        evidence.reject(lambda: evidence.preflight(local), "deployment")
        code.write_bytes(wrong)
        evidence.reject(lambda: evidence.preflight(local), "producer digest")
        stamp.write_text(evidence.digest(wrong), encoding="ascii")
        header.write_bytes(code.with_name("MeshVisibility.h").read_bytes())
        evidence.reject(lambda: evidence.preflight(local), "program identity")
        for path, body in original.items():
            path.write_bytes(body)
        header.write_bytes(code.with_name("MeshVisibility.h").read_bytes())
        evidence.reject(lambda: evidence.preflight(local), "generated ProgramId")
        header.write_bytes(original[header])
        directory_controls(local, code, deployed, stamp)
        runtime = Path(exe).parent / "D3D12"
        if (sys.platform == "win32" and (runtime / "d3d12SDKLayers.dll").is_file()
                and struct.unpack_from("<I", original[code], 56)[0]):
            runtime_controls(local, root)
        audit.check(good == evidence.preflight(local)[3], "program recovery")
        print("Rejected foreign root, deployment, digest, same-name program and header. Restored", len(good))


def public_controls(run, alignment, *, scripted=False, log=None):
    previous, = audit.rows(run / "dynamic/markers/direct-after/frame.tsv", audit.FRAME)
    with tempfile.TemporaryDirectory() as tmp:
        root = shutil.copytree(run / "public-dynamic", Path(tmp) / "public-dynamic")

        def verify():
            evidence.verify_public(root, alignment, previous=int(previous["point"]) + 1,
                                   scenes={int(previous["scene"])}, scripted=scripted, log=log)

        def reject(name, file, fault, reason):
            path = root / name / file
            saved = path.read_bytes()
            fault(path)
            evidence.reject(verify, reason)
            path.write_bytes(saved)

        verify()
        for name, field, value in (
                ("full", "scene", "0"), ("full", "producer", "0"), ("two", "importRevision", "1"),
                ("one", "capacity", "3"), ("one", "graph", "0"), ("one", "outputGraph", "0"),
                ("two", "outputPoint", "1"), ("two", "outputSubmission", "0"),
                ("zero", "indirect", "1"), ("outside", "indirect", "0"),
                ("repeat", "revision", "7"), ("off-full", "graph", "1"), ("direct", "path", "mesh")):
            reject(name, "receipt.tsv", lambda p: mutate(p.parent, p.name, {}, {field: value}), "public")
        for name, field, value in (("swap", "i0", "0"), ("swap", "geometry", "0"),
                                   ("red", "override", "-"), ("cyan", "b", "0")):
            reject(name, "binding.tsv", lambda p: mutate(p.parent, p.name, {}, {field: value}),
                   "public section")
        reject("full", "draws.tsv", lambda p: mutate(p.parent, p.name, {}, {"size": "8"}), "indirect")
        reject("full", "bindings.tsv", lambda p: mutate(
            p.parent, p.name, {"pass": "6", "field": "header"}, {"program": "1"}), "program")
        reject("fallback", "objectToWorld.bin", lambda p: shutil.copyfile(
            root / "rejected" / p.name, p), "public transform")
        reject("moved", "worldToView.bin", lambda p: shutil.copyfile(
            root / "centered" / p.name, p), "public view")
        reject("full", "sync.txt", lambda p: p.unlink(), "public observation scope")
        if not scripted:
            reject("cyan", "lease.rgba", lambda p: shutil.copyfile(root / "green" / p.name, p),
                   "public output pixels")
        verify()
        print("Public receipts, section edits, output dependency and recovery passed", run.name)


def capture_controls(run):
    """Exercise the same offline reader on isolated copies of a completed run."""
    evidence.verify(run)
    original = run / "full"
    _, _, alignment = evidence.run_log(run)
    if (run / "markers").exists():
        marker_controls(run, alignment)
    if (run / "mixed").exists():
        mixed_controls(run, alignment)
    if (run / "dynamic").exists():
        dynamic_controls(run, alignment)
    if (run / "public-dynamic").exists():
        public_controls(run, alignment)
    history_controls(run, alignment)
    record, = audit.rows(original / "frame.tsv", audit.FRAME)
    receipt = {k: int(v) for k, v in record.items()}
    frame = Frame(run.name, receipt["scene"], receipt["publication"], receipt["revision"], 1,
                  receipt["execution"], ("graphics", receipt["point"]))

    def inspect(directory):
        with contextlib.redirect_stdout(io.StringIO()):
            evidence.inspect(directory, receipt, frame, alignment)

    def reject(label, fault, expected):
        with tempfile.TemporaryDirectory() as tmp:
            copy = shutil.copytree(original, Path(tmp) / run.name / original.name)
            fault(copy)
            try:
                inspect(copy)
            except (ValueError, FileNotFoundError) as exc:
                audit.check(expected in str(exc), f"{label}: unexpected rejection {exc}")
                print("rejected", label, str(exc))
            else:
                raise ValueError("accepted " + label)
        inspect(original)

    for file in ("bindings.tsv", "graph.tsv", "sync.txt", "sources.tsv"):
        reject("absent " + file, lambda d: (d / file).unlink(), file)
    for field, changes in (("groups", {"size": "176"}), ("groups", {"input": "1"}),
                           ("items", {"stride": "8"}), ("items", {"mode": "1"}),
                           ("indirect", {"size": "8"}), ("indirect", {"offset": "4"}),
                           ("indirect", {"stage": "128"}), ("indirect", {"usage": "3"}),
                           ("header", {"resource": "9"}), ("header", {"program": "123"}),
                           ("capacity", {"value_or_access": "6"})):
        reject(field + str(changes), lambda d: mutate(
            d, "bindings.tsv", {"pass": "6", "field": field}, changes),
            "program" if "program" in changes else "scalar" if field == "capacity" else "binding")

    def swap(directory):
        path = directory / "bindings.tsv"
        rows = path.read_text().splitlines()
        for i, row in enumerate(rows):
            data = row.split("\t")
            if data[1] == "6" and data[4] in ("bucket", "header"):
                data[4] = "bucket" if data[4] == "header" else "header"
                rows[i] = "\t".join(data)
        path.write_text("\n".join(rows) + "\n")

    reject("equal-length swapped bucket and header", swap, "binding")
    for p, i in (("4", "6"), ("4", "7"), ("5", "7"), ("6", "2"), ("6", "11"),
                 ("7", "4"), ("7", "11")):
        reject(f"missing token {p}.{i}", lambda d: mutate(
            d, "bindings.tsv", {"pass": p, "field": "access", "value_or_access": i}, None),
            "missing consumption")
    for file, select, change, reason in (
            ("bindings.tsv", {"pass": "4", "field": "items"}, {"command": "3"}, "command"),
            ("bindings.tsv", {"pass": "7", "field": "visibility"}, None, "missing consumption"),
            ("graph.tsv", {"pass": "6", "access": "10"}, None, "graph"),
            ("graph.tsv", {"pass": "6", "access": "11"}, {"input": "1"}, "graph"),
            ("graph.tsv", {"pass": "7", "access": "11"}, {"point": "0"}, "graph"),
            ("sources.tsv", {"file": "header.bin"}, None, "missing capture"),
            ("sources.tsv", {"file": "color.rgba"}, {"boundary": "0"}, "boundary"),
            ("sources.tsv", {"file": "groups.bin"}, {"version": "1"}, "source"),
            ("sources.tsv", {"file": "items.bin"}, {"execution": "0"}, "foreign submission")):
        reject(f"{file} {select} {change}", lambda d: mutate(d, file, select, change), reason)

    def replace(directory, text, wrong):
        path = directory / "sync.txt"
        value = path.read_text()
        audit.check(text in value, "mutation not applied")
        path.write_text(value.replace(text, wrong, 1))

    for text, wrong in (("IndirectArgumentRead@DrawIndirect", "ShaderRead@Mesh"),
                        ("ShaderRead@Fragment|Compute|Mesh", "ShaderRead@Compute|Mesh"),
                        ("ColorAttachment -> ShaderReadOnly", "ColorAttachment -> CopySource"),
                        ("ColorAttachmentWrite@ColorAttachmentOutput -> ShaderRead@Fragment",
                         "ColorAttachmentWrite@ColorAttachmentOutput -> ShaderRead@Mesh"),
                        ("before p6 Undefined", "before p6 ColorAttachment"),
                        ("before p6 DepthAttachment", "before p6 Undefined"),
                        ("at export ColorAttachment", "at export CopySource"),
                        ("before observation 6 ColorAttachment", "before observation 6 Undefined")):
        reject(text, lambda d: replace(d, text, wrong), "barrier")
    evidence.verify(run)
    print("restored", run)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    modes = parser.add_mutually_exclusive_group()
    modes.add_argument("--capture", type=Path)
    modes.add_argument("--scripted-graphs", type=Path, help="isolated CPU recordings only")
    modes.add_argument("--record", type=Path, help="record and audit the scripted marker graph")
    args = parser.parse_args()
    if args.record:
        exe, programs, probes, _ = evidence.preflight(args.record)
        installation_controls(args.record)
        with tempfile.TemporaryDirectory() as tmp:
            output = Path(tmp) / "scripted"
            result = subprocess.run([exe, "scripted", programs, probes, output],
                                    check=True, stdout=subprocess.PIPE, text=True)
            public_controls(output, 512, scripted=True,
                            log=[s for s in result.stdout.splitlines() if s.startswith("session frame ")])
            marker_controls(output, 512, scripted=True)
            mixed_controls(output, 512, scripted=True)
            dynamic_controls(output, 512, scripted=True)
    elif args.capture:
        capture_controls(args.capture)
    elif args.scripted_graphs:
        # TestDevice's FakeBackend advertises a 512-byte constant alignment.
        history_controls(args.scripted_graphs, 512, scripted=True)
        if (args.scripted_graphs / "markers").exists():
            marker_controls(args.scripted_graphs, 512, scripted=True)
        if (args.scripted_graphs / "mixed").exists():
            mixed_controls(args.scripted_graphs, 512, scripted=True)
        if (args.scripted_graphs / "dynamic").exists():
            dynamic_controls(args.scripted_graphs, 512, scripted=True)
        if (args.scripted_graphs / "public-dynamic").exists():
            public_controls(args.scripted_graphs, 512, scripted=True)
    else:
        unittest.main(argv=[sys.argv[0]])
