"""Drive the Viewer through Win32 input and verify the presented frames and GPU probes."""

import argparse
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import time

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "sandbox" / "tests"))
from win32_sandbox_window import SandboxWindow, check

from run_offscreen_check import (
    PREFIX, D3D12_DEBUG_ENV, check_layers, d3d12_evidence, layer_environment, layer_settings, require,
)


class ViewerWindow(SandboxWindow):
    def __init__(self, pid):
        super().__init__(pid, "OrigoViewerWindow")

    def type_x(self):
        hwnd = self._handle()
        check(self._post(hwnd, 0x0102, ord("5"), 1), "PostMessageW (WM_CHAR)")
        check(self._post(hwnd, 0x0100, 0x0D, 1), "PostMessageW (Return down)")
        check(self._post(hwnd, 0x0101, 0x0D, 0xC0000001), "PostMessageW (Return up)")


class Driver:
    def __init__(self, process, stream):
        self.process = process
        self.stream = stream
        self.records = []
        self.window = ViewerWindow(process.pid)

    def collect(self):
        while True:
            offset = self.stream.tell()
            line = self.stream.readline()
            if not line.endswith(b"\n"):
                self.stream.seek(offset)
                return
            text = line.decode("utf-8", errors="replace").strip()
            if text.startswith(PREFIX):
                self.records.append(json.loads(text[len(PREFIX):]))

    def wait(self, description, predicate):
        deadline = time.monotonic() + 10
        while time.monotonic() < deadline:
            self.collect()
            result = predicate()
            if result:
                return result
            require(self.process.poll() is None,
                    f"Viewer exited with {self.process.returncode} while waiting for {description}")
            time.sleep(0.02)
        raise ValueError(f"timed out waiting for {description}")

    def event(self, kind, start=0, match=lambda _: True):
        return next((record for record in self.records[start:]
                     if record["event"] == kind and match(record)), None)

    def click(self, name):
        self.collect()
        controls = [record for record in self.records
                    if record["event"] == "control" and record["name"] == name]
        require(controls, f"missing ImGui control {name}")
        x0, y0, x1, y1 = controls[-1]["rect"]
        self.window.click(int((x0 + x1) / 2), int((y0 + y1) / 2))
        # Wait for the input queue to consume both edges before issuing another action.
        start = len(self.records)
        self.wait(f"output after {name}", lambda: len([
            event for event in self.records[start:] if event["event"] == "window-output"
        ]) >= 3)

    def probe_group(self, publication, right_x):
        seq = publication["sequence"]

        def group():
            entries = [entry for entry in self.records
                       if entry["event"] == "window-probe" and entry["sequence"] == seq]
            return entries if len(entries) >= 4 else None

        probes = self.wait(f"four GPU probes for scene submission {seq}", group)
        require([(probe["key"], probe["section"]) for probe in probes] ==
                [("left", 0), ("left", 1), ("right", 0), ("right", 1)],
                "unexpected probe identities")
        for entry in probes:
            require("error" not in entry and entry["revision"] == publication["revision"]
                    and entry["point"] == publication["point"] and entry["rasterEnabled"]
                    and entry["geometry"] == probes[0]["geometry"]
                    and entry["material"] == probes[entry["section"]]["material"]
                    and entry["rgba"] == ([1, 0, 0, 1] if entry["section"] == 0 else [0, 1, 0, 1])
                    and entry["transformedPoint"] ==
                    [-1 if entry["key"] == "left" else right_x, 2, 3, 1],
                    f"wrong GPU data for scene submission {seq}: {entry}")
        return probes

    def presented(self, start=0, **match):
        def expected(entry):
            return (entry["status"] in ("presented", "suboptimal") and entry["draws"] > 0
                    and all(entry[key] == value for key, value in match.items()))

        return self.wait(f"presented output submission {match}",
                         lambda: self.event("window-output", start, expected))

    def drive(self, backend):
        self.wait("Viewer window", self.window.find)
        device = self.wait("device", lambda: self.event("device"))
        require(device["backend"] == backend, "wrong Viewer backend")
        first = self.presented()
        initial = self.event("window-publication", match=lambda entry: entry["sequence"] == 1)
        self.probe_group(initial, 3)
        self.click("Inspect graphs")
        self.click("Right")
        self.click("X")
        self.window.type_x()
        self.click("Apply")
        edit = self.wait("Right transform edit", lambda: self.event("edit"))
        require(edit["key"] == "right" and edit["translation"] == [5, 0, 0],
                f"ImGui applied the wrong edit: {edit}")
        changed = self.wait("112-byte scene submission", lambda: self.event(
            "window-publication", match=lambda entry: entry["bytes"] == 112))
        require(changed["uploads"] == [1, 0, 0, 0]
                and changed["revision"] == initial["revision"] + 1 and changed["hostRead"],
                "the edit did not record a single instance update and a HostRead barrier")
        edited_probes = self.probe_group(changed, 6)
        require(edited_probes[2]["instance"] == edit["instance"], "edited the wrong instance")
        drawn = self.presented(sceneSubmissionSequence=changed["sequence"])
        require(drawn["sceneSubmissionPoint"] == changed["point"] and drawn["scene"] == changed["scene"]
                and drawn["outputSubmissionPoint"] > changed["point"] and drawn["graph"]
                and drawn["passes"] == ["Clear Viewer background", "Viewer overlay"]
                and drawn["presentExport"], f"unexpected graph pairing or output submission export: {drawn}")

        start = len(self.records)
        self.click("Read GPU")
        repeated = self.wait("zero-byte readback scene submission", lambda: self.event(
            "window-publication", start, lambda entry: entry["probeStatus"] == 1))
        require(repeated["bytes"] == 0 and repeated["uploads"] == [0, 0, 0, 0]
                and repeated["revision"] == changed["revision"] and repeated["hostRead"],
                "explicit GPU read changed the scene")
        self.probe_group(repeated, 6)
        self.window.resize(880, 670)
        self.window.resize(1080, 820)
        resized = self.presented(extent=[1080, 820])
        require(resized["generation"] > first["generation"], "resize did not rebuild the swapchain")

        self.window.minimize()
        self.wait("minimized", lambda: self.event("minimized"))
        minimized_at = next(i for i, entry in enumerate(self.records)
                            if entry["event"] == "minimized")
        time.sleep(0.20)
        self.collect()
        require(not self.event("window-publication", minimized_at)
                and not self.event("window-output", minimized_at),
                "Viewer submitted a new frame while minimized")
        self.window.restore()
        self.wait("restored", lambda: self.event("restored"))
        restored = self.presented(minimized_at, extent=[1080, 820])
        require(restored["generation"] > resized["generation"],
                "restore did not resume at a new swapchain generation")
        start = len(self.records)
        self.click("Read GPU")
        after_restore = self.wait("readback after restore", lambda: self.event(
            "window-publication", start, lambda entry: entry["probeStatus"] == 1))
        self.probe_group(after_restore, 6)
        self.window.close()
        require(self.process.wait(timeout=10) == 0, "Viewer failed to shut down")
        self.collect()
        require(self.records[-1] == {"event": "complete", "status": "passed"},
                "missing successful Viewer shutdown")


def run(args):
    viewer = args.viewer.resolve()
    output = args.output.resolve()
    output.mkdir(parents=True, exist_ok=False)
    env = os.environ.copy()
    if args.backend == "vulkan":
        env = layer_environment(layer_settings("sync"))
    else:
        env[D3D12_DEBUG_ENV] = "1"
    command = [str(viewer), "--backend", args.backend, "--window-diagnostics"]
    if args.adapter:
        command.extend(["--adapter", args.adapter])
    path = output / "native.log"
    with tempfile.TemporaryDirectory(prefix="origo-viewer-window-") as cwd:
        with path.open("wb") as log, path.open("rb") as reader:
            child = subprocess.Popen(command, cwd=cwd, env=env, stdout=log, stderr=subprocess.STDOUT)
            driver = Driver(child, reader)
            try:
                driver.drive(args.backend)
            finally:
                if child.poll() is None:
                    try:
                        if driver.window.find():
                            driver.window.close()
                        child.wait(timeout=6)
                    except (OSError, subprocess.TimeoutExpired):
                        child.kill()
                        child.wait()
    text = path.read_text(encoding="utf-8", errors="replace")
    if args.backend == "vulkan":
        validation = {"status": "passed", "mode": "sync", "layers": check_layers(text, "sync")}
    else:
        validation = d3d12_evidence(text, allowed_warnings=())
        require(validation["status"] == "passed", validation.get("error", "D3D12 validation failed"))
    manifest = {"backend": args.backend, "validation": validation, "records": [
        record for record in driver.records if record["event"] != "control"
    ]}
    (output / "manifest.json").write_text(json.dumps(manifest, indent=2) + "\n", encoding="utf-8")
    print(f"{args.backend}: instance edit, GPU readback, graph pairing, resize and restore passed")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--viewer", required=True, type=Path)
    parser.add_argument("--backend", required=True, choices=("vulkan", "d3d12"))
    parser.add_argument("--output", required=True, type=Path, help="new evidence directory")
    parser.add_argument("--adapter", help="Vulkan UUID or D3D12 LUID")
    args = parser.parse_args()
    try:
        run(args)
    except (OSError, ValueError, KeyError, subprocess.TimeoutExpired) as error:
        print(f"Viewer window check failed: {error}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
