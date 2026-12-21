"""Check graph, pixel and timing diagnostics without a GPU."""

from contextlib import redirect_stderr, redirect_stdout
import copy
import io
import json
from pathlib import Path
import subprocess
import tempfile
import unittest
from unittest import mock

from src.rhi.tests import run_triangle as runner


UUID = "0a000000-0000-0000-0000-000000000001"
PLAN = """p0 "DrawTriangle" graphics
p1 "ReadColor" copy
barrier r0 color mip[0,1) layer[0,1) before p0 Undefined -> ColorAttachment None@None -> ColorAttachmentWrite@ColorAttachmentOutput h0
barrier r0 color mip[0,1) layer[0,1) before p1 ColorAttachment -> CopySource ColorAttachmentWrite@ColorAttachmentOutput -> CopyRead@Copy h1 h2
barrier r1 bytes[0,140) at export CopyWrite@Copy -> HostRead@Host h3 h4
"""


def records(execution, *, pixel="0080ffff", last=None, point=1, uuid=UUID, plan=PLAN):
    rows = [f"device vulkan Develop {uuid} - Test GPU", f"path {execution}",
            f"frame 0 {point} 7 5 RGBA8_UNORM 0 28 {pixel * 34}{last or pixel}"]
    if execution == "graph":
        rows.append("graph " + json.dumps({"dump": plan}))
    return "".join("ORIGO_READBACK " + row + "\n" for row in rows)


class TriangleTests(unittest.TestCase):
    def setUp(self):
        directory = tempfile.TemporaryDirectory()
        self.addCleanup(directory.cleanup)
        self.root = Path(directory.name)
        self.manual = self.root / "manual.exe"
        self.graph = self.root / "graph.exe"
        for exe in (self.manual, self.graph):
            exe.write_bytes(b"test")
            exe.chmod(0o755)

    def launch(self, manual, graph=None, *, expected, adapter=None):
        commands = []
        args = ["--backend", "vulkan", "--ctest", "--manual", str(self.manual)]
        if graph:
            args.extend(["--graph", str(self.graph)])
        if adapter:
            args.extend(["--adapter", adapter])

        def run(command, *, cwd, stdout, env, **kwargs):
            self.assertNotEqual(cwd, self.root)
            self.assertIn(str(self.root), env["PATH"])
            commands.append(Path(command[0]).name)
            text = manual if commands[-1] == self.manual.name else graph
            stdout.write(text.encode())
            return subprocess.CompletedProcess(command, 77 if "no-adapter" in text else 0)

        output = io.StringIO()
        with mock.patch.object(subprocess, "run", side_effect=run), redirect_stdout(output), redirect_stderr(output):
            status = runner.main(args)
        self.assertEqual(status, expected, output.getvalue())
        if status == 0:
            self.assertEqual(commands, ["manual.exe", "graph.exe"] if graph else ["manual.exe"])
        return output.getvalue()

    def test_independent_manual_and_graph(self):
        self.launch(records("manual", pixel="007fffff"), expected=0)
        self.launch(records("manual"), records("graph"), expected=0)
        self.assertIn("execution path", self.launch(records("manual"), records("manual"), expected=1))
        self.assertIn("submission 1", self.launch(records("manual", point=2), expected=1))

    def test_recipe_rejects_both_wrong_and_isolates_graph_faults(self):
        for pixel in ("0082ffff", "0180ffff", "0080feff", "0080fffe"):
            graph = records("graph", last=pixel)
            self.assertIn("manual: triangle: compare: triangle mismatch at (6, 4)",
                          self.launch(records("manual", last=pixel), graph, expected=1))
            self.assertIn("graph: triangle: compare: triangle mismatch at (6, 4)",
                          self.launch(records("manual"), graph, expected=1))

    def test_green_tolerance_does_not_mask_path_difference(self):
        self.assertIn("difference at (6, 4) G: 128 vs 127",
                      self.launch(records("manual"), records("graph", last="007fffff"), expected=1))

    def test_adapter_checked_before_exact_comparison(self):
        text = self.launch(records("manual"), records("graph", uuid=UUID[:-1] + "2", pixel="0081ffff"),
                           expected=1)
        self.assertIn("different backends or adapters", text)
        self.assertNotIn("difference at", text)

    def test_barrier_order_scope_count_and_ranges(self):
        lines = PLAN.splitlines()
        for plan in (PLAN.replace("before p0", "before p1"), PLAN.replace("HostRead", "CopyRead"),
                     PLAN.replace("140", "139"), PLAN.replace("CopySource", "Undefined"),
                     PLAN + lines[-1], "\n".join(lines[:2] + lines[2:][::-1])):
            self.assertIn("barriers", self.launch(records("manual"), records("graph", plan=plan), expected=1))

    def test_skip_requires_auto_and_no_previous_success(self):
        missing = "ORIGO_READBACK no-adapter\n"
        self.launch(missing, expected=77)
        self.launch(missing, adapter=UUID, expected=1)
        self.launch(records("manual"), missing, expected=1)

    def test_mismatched_footprints(self):
        first = {"executionPath": "manual", "device": {"backendKind": "vulkan", "uuid": UUID, "luid": None},
                 "frames": [{"completion": {"value": 1}, "offsetBytes": 0, "rowPitchBytes": 28}]}
        second = copy.deepcopy(first)
        second["executionPath"] = "graph"
        second["frames"][0]["rowPitchBytes"] = 32
        with self.assertRaisesRegex(ValueError, "footprint"):
            runner.compare((first, b""), (second, b""))


def sample(backend="vulkan"):
    # The interval straddles a wrap. Both timebases give 2 ns per tick.
    clock = {"stage": "all-commands", "validBits": 8, "ticksPerSecond": 0, "nanosecondsPerTick": 2.0}
    if backend == "d3d12":
        clock.update(stage="end-of-pipe", ticksPerSecond=500_000_000, nanosecondsPerTick=0)
    return {"device": {"backendKind": backend}, "queueClock": clock.copy(),
            "gpuTiming": {"clock": clock, "graphicsTimelineValue": 1, "upperBoundNs": 100,
                          "ticks": [250, 251, 2, 3, 5, 7], "graphNanoseconds": 26,
                          "passes": [{"pass": 0, "name": "DrawTriangle", "begin": 1, "end": 2, "nanoseconds": 14},
                                     {"pass": 1, "name": "ReadColor", "begin": 3, "end": 4, "nanoseconds": 4}]}}


class TimingTests(unittest.TestCase):
    def test_modes_and_wrapped_clocks(self):
        runner.check_timing({}, "off")
        for backend in ("vulkan", "d3d12"):
            report = sample(backend)
            runner.check_timing(report, "all")
            timing = report["gpuTiming"]
            timing["ticks"] = [250, 251, 2, 7]
            timing["passes"].pop()
            runner.check_timing(report, "draw")
            timing["ticks"] = [250, 7]
            timing["passes"].clear()
            runner.check_timing(report, "graph")

    def test_wrong_mode_count_or_submission(self):
        with self.assertRaisesRegex(ValueError, "disabled"):
            runner.check_timing(sample(), "off")
        with self.assertRaisesRegex(ValueError, "Missing"):
            runner.check_timing({}, "graph")
        with self.assertRaisesRegex(ValueError, "markers"):
            runner.check_timing(sample(), "draw")
        report = sample()
        report["gpuTiming"]["graphicsTimelineValue"] = 2
        with self.assertRaisesRegex(ValueError, "submission"):
            runner.check_timing(report, "all")

    def test_wrong_pass_and_interval(self):
        for key, value, message in (("name", "DrawTriangle", "selection"), ("pass", 0, "markers"),
                                    ("begin", 2, "markers"), ("nanoseconds", 5, "ReadColor interval")):
            report = sample()
            report["gpuTiming"]["passes"][1][key] = value
            with self.assertRaisesRegex(ValueError, message):
                runner.check_timing(report, "all")

    def test_clock_source_stage_and_scale(self):
        for backend, field in (("vulkan", "nanosecondsPerTick"), ("d3d12", "ticksPerSecond")):
            report = sample(backend)
            report["gpuTiming"]["clock"][field] *= 2
            with self.assertRaisesRegex(ValueError, "queue clock"):
                runner.check_timing(report, "all")
            report["queueClock"][field] *= 2
            with self.assertRaisesRegex(ValueError, "graph interval"):
                runner.check_timing(report, "all")
            for key, value, message in (("validBits", 65, "bit width"), ("stage", "unknown", "stage"),
                                        (field, 0, "Invalid")):
                report = sample(backend)
                report["gpuTiming"]["clock"][key] = report["queueClock"][key] = value
                with self.assertRaisesRegex(ValueError, message):
                    runner.check_timing(report, "all")

    def test_tick_order_quantization_and_bound(self):
        for key, value, message in (("ticks", [250, 251, 2, 1, 5, 7], "Misordered"),
                                    ("ticks", [250, 251, -1, 3, 5, 7], "markers"),
                                    ("upperBoundNs", 510, "wrap"), ("upperBoundNs", 23, "graph interval"),
                                    ("graphNanoseconds", 25, "graph interval")):
            report = sample()
            report["gpuTiming"][key] = value
            with self.assertRaisesRegex(ValueError, message):
                runner.check_timing(report, "all")
