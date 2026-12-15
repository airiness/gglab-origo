"""Capture the First World fixed views and preserve images, native logs and graph evidence."""

import argparse
import hashlib
import json
from pathlib import Path
import struct
import subprocess
import sys
import tempfile
import zlib

from viewer_test_support import (
    PREFIX, artifact_hashes, require, validation_environment, validation_evidence, verify_work,
)


SHOTS = {"overview": 0, "reverse": 2, "reverse-edited": 2}
EXTENT = (960, 720)
BACKGROUND = bytes((71, 86, 99))
VIEW_FIELDS = ("shot", "extent", "animationPhaseSeconds", "worldToView", "verticalFovRadians",
               "nearPlaneMeters", "clearColor", "directionalLight", "light")


def adapter_id(device):
    adapter = device["adapter"]
    return adapter.get("uuid") or adapter["luid"]


def verify_view(frame, shot):
    require(frame["shot"] == shot and tuple(frame["extent"]) == EXTENT
            and frame["animationPhaseSeconds"] == SHOTS[shot], "incorrect shot inputs")


def verify_geometry(frame, first):
    fields = ("geometryUploads", "geometryBytes", "geometryDirectoryBytes", "geometrySectionBytes",
              "geometryPaddingBytes", "geometryClearBytes", "geometryClearDispatches")
    actual = [frame[name] for name in fields]
    # Offscreen uses the exact-fit fixture. The window exercises the normal Viewer budget.
    storage = 74944 if frame["event"] == "courtyard-capture" else 128 * 1024
    expected = [5, 74664, 160, 96, 24, storage, 1] if first else [0] * len(fields)
    require(actual == expected, f"unexpected geometry storage traffic {actual}")


def verify_graphs(scene, output, scene_point, output_point, revision, target):
    require(scene["point"] == scene_point < output_point == output["point"]
            and "Geometry Pass" in [entry["name"] for entry in scene["passes"]]
            and [entry["name"] for entry in output["passes"]] == ["Composite scene color"],
            "incorrect recorded Scene and Output graph passes or points")
    names = [entry["name"] for entry in output["resources"]]
    sampled = [access for access in output["passes"][0]["accesses"]
               if names[access["resource"]] == "Scene Color"]
    require(len(sampled) == 1 and sampled[0]["sources"][0]["importedRevision"] == revision
            and target in names, "composite must read the exact Scene Color revision")


def verify_image(rgb):
    require(len(rgb) == EXTENT[0] * EXTENT[1] * 3, "unexpected RGB8 byte count")
    samples = [rgb[i:i + 3] for i in range(0, len(rgb), 64 * 3)]
    require(all(abs(a - b) <= 2 for a, b in zip(samples[0], BACKGROUND))
            and len(set(samples)) > 24, "expected the clear sky and shaded geometry, not a blank image")


def read_ppm(path):
    header = f"P6\n{EXTENT[0]} {EXTENT[1]}\n255\n".encode("ascii")
    data = path.read_bytes()
    require(data.startswith(header), "unexpected courtyard PPM header")
    return data[len(header):]


def save_png(path, rgb):
    def chunk(kind, data):
        return struct.pack(">I", len(data)) + kind + data + struct.pack(">I", zlib.crc32(kind + data))

    stride = 3 * EXTENT[0]
    filtered = b"".join(b"\0" + rgb[i:i + stride] for i in range(0, len(rgb), stride))
    png = (b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", *EXTENT, 8, 2, 0, 0, 0))
           + chunk(b"sRGB", b"\0") + chunk(b"IDAT", zlib.compress(filtered)) + chunk(b"IEND", b""))
    path.write_bytes(png)
    return {"path": path.name, "sha256": hashlib.sha256(png).hexdigest(),
            "rgbSha256": hashlib.sha256(rgb).hexdigest()}


def difference(a, b):
    require(len(a) == len(b), "cannot compare images with different extents")
    histogram = [0] * 256
    total = 0
    for i in range(0, len(a), 3):
        dr, dg, db = (abs(a[i + c] - b[i + c]) for c in range(3))
        histogram[max(dr, dg, db)] += 1
        total += dr + dg + db
    return {"changedPixels": sum(histogram[1:]), "pixelsOverTwo": sum(histogram[3:]),
            "maxChannelDelta": max(i for i, count in enumerate(histogram) if count),
            "meanChannelDelta": total / len(a)}


def offscreen(cmd, env, cwd, out, shot, args):
    logpath = out / "offscreen.log"
    image = Path(cwd) / f"{shot}.ppm"
    with logpath.open("wb") as log:
        result = subprocess.run([*cmd, "--capture-offscreen", str(image)], cwd=cwd, env=env,
                                stdout=log, stderr=subprocess.STDOUT, timeout=40)
    if result.returncode == 77 and not args.strict_validation:
        return None
    text = logpath.read_text(encoding="utf-8", errors="replace")
    require(result.returncode == 0, f"offscreen capture exited {result.returncode}; see {logpath}\n{text[-3000:]}")
    records = [json.loads(line[len(PREFIX):]) for line in text.splitlines() if line.startswith(PREFIX)]
    require(records[-1] == {"event": "complete", "status": "passed"}, "offscreen shutdown failed")
    device, = [record for record in records if record["event"] == "device"]
    require(device["backend"] == args.backend, "incorrect offscreen backend")
    initial, repeat = [record for record in records if record["event"] == "courtyard-capture"]
    work = verify_work(records, args.geometry_work)
    if args.geometry_work is not None:
        require(len(work) == 2 and all(item["testedInstances"] == item["passedInstances"] == 9
                and item["requestedCount"] == item["materialMapCapacity"] == 25 for item in work),
                "expected statistics for both offscreen submissions")
    require(not initial["repeat"] and repeat["repeat"]
            and initial["scene"] == repeat["scene"] and initial["sceneRevision"] == repeat["sceneRevision"]
            and initial["outputSubmissionPoint"] < repeat["sceneSubmissionPoint"]
            and repeat["sceneSubmissionSequence"] == initial["sceneSubmissionSequence"] + 1
            and initial["tableBytes"] == 2512 and initial["tableUploads"] == [9, 5, 8, 25]
            and repeat["tableBytes"] == 0,
            "offscreen capture must reuse all scene tables and geometry on its second frame")
    verify_geometry(initial, True)
    verify_geometry(repeat, False)
    for frame in (initial, repeat):
        verify_view(frame, shot)
        require(frame["draws"] == 25 and frame["triangles"] == 4250, "missing courtyard geometry")
        verify_graphs(frame["sceneGraph"], frame["outputGraph"], frame["sceneSubmissionPoint"],
                      frame["outputSubmissionPoint"], frame["colorRevision"], "Offscreen output")
    rgb = read_ppm(image)
    verify_image(rgb)
    return rgb, {"device": device, "frames": [initial, repeat], "nativeLog": logpath.name, "work": work,
                 "validation": validation_evidence(text, args.backend, args.strict_validation),
                 "image": save_png(out / "offscreen.png", rgb)}


def capture_window(cmd, env, cwd, out, shot, offscreen_view, args):
    from run_window_check import Driver

    logpath = out / "window.log"
    with logpath.open("wb") as log, logpath.open("rb") as reader:
        process = subprocess.Popen([*cmd, "--window-diagnostics"], cwd=cwd, env=env,
                                   stdout=log, stderr=subprocess.STDOUT)
        driver = Driver(process, reader, True)
        try:
            driver.wait("capture window", driver.window.find)
            device = driver.wait("window device", lambda: driver.event("device"))
            require(device["backend"] == args.backend, "incorrect window backend")
            initial = driver.wait("initial scene", lambda: driver.event("window-publication"))
            verify_view(initial, shot)
            verify_geometry(initial, True)
            require(initial["bytes"] == 2512 and initial["uploads"] == [9, 5, 8, 25],
                    "unexpected initial window uploads")

            def sample_after(min_sequence):
                for entry in reversed(driver.records):
                    if (entry["event"] == "window-output" and entry["status"] == "presented"
                            and entry["sceneSubmissionSequence"] >= min_sequence):
                        capture = driver.window.capture_rgb()
                        if capture and capture[0] == EXTENT and all(
                            abs(a - b) <= 2 for a, b in zip(capture[1][:3], BACKGROUND)
                        ):
                            return capture[1], entry
                        return None
                return None

            rgb, first = driver.wait("first composed image", lambda: sample_after(initial["sequence"] + 1))
            again, second = driver.wait("unchanged composed image", lambda: sample_after(
                first["sceneSubmissionSequence"] + 1))
            verify_image(rgb)
            require(again == rgb, "paused window images must match across presented frames")
            frames = []
            for output in (first, second):
                frame = driver.event("window-publication", match=lambda entry:
                    entry["sequence"] == output["sceneSubmissionSequence"])
                require(frame and frame["scene"] == initial["scene"] == output["scene"]
                        and frame["revision"] == initial["revision"] and frame["bytes"] == frame["geometryBytes"] == 0
                        and frame["rasterDraws"] == 25 and frame["triangles"] == 4250
                        and not frame["animationPlaying"] and frame["directionalLight"]
                        and [frame[key] for key in VIEW_FIELDS] == [offscreen_view[key] for key in VIEW_FIELDS],
                        "window and offscreen must use the same view and the window must remain unchanged")
                require(output["draws"] == 0 and output["presentExport"]
                        and output["sceneSubmissionPoint"] == frame["point"]
                        and output["colorRevision"] == frame["colorRevision"],
                        "capture window must present the published color without an overlay")
                verify_graphs(frame["graphSnapshot"], output["graphSnapshot"], frame["point"],
                              output["outputSubmissionPoint"], frame["colorRevision"], "Swapchain")
                verify_geometry(frame, False)
                frames.append({"scene": frame, "output": output})
            driver.finish()
            work = verify_work(driver.records, args.geometry_work)
            require(all(item["testedInstances"] == item["passedInstances"] == 9
                        and item["requestedCount"] == item["materialMapCapacity"] == 25 for item in work),
                    "unexpected statistics for a fixed window shot")
        finally:
            if process.poll() is None:
                try:
                    if driver.window.find():
                        driver.window.close()
                    process.wait(timeout=6)
                except (OSError, subprocess.TimeoutExpired):
                    process.kill()
                    process.wait()
    text = logpath.read_text(encoding="utf-8", errors="replace") if args.strict_validation else ""
    return rgb, {"device": device, "initialScene": initial, "frames": frames, "work": work,
                 "nativeLog": logpath.name,
                 "validation": validation_evidence(text, args.backend, args.strict_validation),
                 "image": save_png(out / "window.png", rgb)}


def verify_reference(candidate, reference):
    require(candidate["backend"] == reference["backend"] and candidate["encoding"] == reference["encoding"],
            "reference manifest uses a different backend or encoding")
    for shot, case in candidate["shots"].items():
        for path in ("offscreen", "window"):
            if path not in case:
                continue
            actual, expected = case[path], reference["shots"][shot][path]
            require(actual["device"]["adapter"] == expected["device"]["adapter"],
                    f"{shot} {path}: reference uses a different adapter or driver")
            require(actual["image"]["rgbSha256"] == expected["image"]["rgbSha256"],
                    f"{shot} {path}: exact RGB mismatch against the same-device reference")


def run(args, cwd, out):
    viewer = args.viewer.resolve()
    env = validation_environment(args.backend, args.strict_validation)
    images = {}
    cases = {}
    for shot in SHOTS:
        path = out / shot
        path.mkdir()
        cmd = [str(viewer), "--backend", args.backend, "--courtyard-shot", shot]
        if args.geometry_work is not None:
            cmd.extend(("--geometry-work", args.geometry_work))
        if args.adapter:
            cmd.extend(("--adapter", args.adapter))
        captured = offscreen(cmd, env, cwd, path, shot, args)
        if captured is None:
            return 77
        rgb, evidence = captured
        images[shot] = rgb
        case = {"offscreen": evidence}
        if not args.offscreen_only:
            displayed, window = capture_window(cmd, env, cwd, path, shot, evidence["frames"][0], args)
            require(adapter_id(window["device"]) == adapter_id(evidence["device"]),
                    "window and offscreen selected different adapters; choose one with --adapter")
            stats = difference(displayed, rgb)
            # This is a same-device window/offscreen path check, not a cross-device golden threshold.
            require(stats["pixelsOverTwo"] <= (EXTENT[0] * EXTENT[1]) // 100
                    and stats["meanChannelDelta"] <= 0.2,
                    f"window and offscreen images differ beyond the presentation tolerance: {stats}")
            case.update(window=window, windowVsOffscreen=stats)
        cases[shot] = case
    require(images["overview"] != images["reverse"], "the two camera poses produced the same image")
    reverse, edited = (cases[shot]["offscreen"]["frames"][0] for shot in ("reverse", "reverse-edited"))
    require([reverse[key] for key in VIEW_FIELDS[1:]] == [edited[key] for key in VIEW_FIELDS[1:]]
            and edited["sceneRevision"] == reverse["sceneRevision"] + 1,
            "the edited shot must differ by one scene edit at the same pose")
    edit_diff = difference(images["reverse"], images["reverse-edited"])
    area = EXTENT[0] * EXTENT[1]
    require(area // 1000 < edit_diff["pixelsOverTwo"] < area // 20,
            f"the translation must change a localized part of the image: {edit_diff}")
    manifest = {"schemaVersion": 1, "backend": args.backend, "encoding": "sRGB RGB8",
                "artifacts": artifact_hashes(viewer, overlay=False), "shots": cases,
                "translatedBlockVsReverse": edit_diff}
    (out / "manifest.json").write_text(json.dumps(manifest, indent=2) + "\n", encoding="utf-8")
    if args.reference:
        verify_reference(manifest, json.loads(args.reference.read_text(encoding="utf-8")))
    paths = "offscreen" if args.offscreen_only else "offscreen and window"
    print(f"{args.backend}: {len(SHOTS)} {paths} captures and identical zero-edit repeats passed")
    return 0


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--viewer", required=True, type=Path)
    parser.add_argument("--backend", required=True, choices=("vulkan", "d3d12"))
    parser.add_argument("--adapter", help="Vulkan UUID or D3D12 LUID")
    parser.add_argument("--strict-validation", action="store_true")
    parser.add_argument("--geometry-work", help="request statistics with auto or an explicit capacity")
    parser.add_argument("--offscreen-only", action="store_true", help="do not require a Win32 desktop")
    parser.add_argument("--output", type=Path, help="new evidence directory")
    parser.add_argument("--reference", type=Path, help="compare RGB hashes to a same-device manifest")
    args = parser.parse_args()
    if not args.offscreen_only and args.output is None:
        parser.error("window capture requires --output")
    try:
        with tempfile.TemporaryDirectory(prefix="origo-courtyard-shot-") as cwd:
            out = args.output.resolve() if args.output else Path(cwd) / "evidence"
            out.mkdir(parents=True, exist_ok=False)
            return run(args, cwd, out)
    except (OSError, ValueError, KeyError, subprocess.TimeoutExpired) as error:
        print(f"Viewer courtyard capture failed: {error}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    sys.exit(main())
