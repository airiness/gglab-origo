"""Check one relocated Origo capture from the archive alone."""

import argparse
import hashlib
import json
from pathlib import Path
import re
import stat
import sys
import time

from d3d12_diagnostics import d3d12_evidence
from rhi_diagnostics import check_teardown
from vulkan_layers import check_diagnostics, check_layers


MAX_BYTES = 16 * 1024 * 1024
FILES = (("receipt", "receipt.json", "rhi-readback/3"),
         ("recipe", "recipe.json", "clear-recipe/1"),
         ("native", "native.log", "readback-log/1"),
         ("red", "red.npy", "npy/1.0"), ("cyan", "cyan.npy", "npy/1.0"))
RECIPE_SHA256 = "7fcac506865a7daa64e445ae8dcd7c2ae48b7c75b971dcb2ed6997de0ad9fb2e"
COLORS = (("red", [255, 0, 0, 255]), ("cyan", [0, 255, 255, 255]))
WIDTH, HEIGHT = 7, 5
ROW = WIDTH * 4
NPY = (b"\x93NUMPY\x01\x00\x76\x00"
       b"{'descr': '|u1', 'fortran_order': False, 'shape': (5, 7, 4)}").ljust(127) + b"\n"


def require(condition, message):
    if not condition:
        raise ValueError(message)


def same(actual, expected, name):
    # Distinguish true, 1.0 and 1 in typed fields.
    require(json.dumps(actual, sort_keys=True, allow_nan=False) ==
            json.dumps(expected, sort_keys=True, allow_nan=False), "Mismatch in " + name)


def unique(pairs):
    result = {}
    for name, value in pairs:
        require(name not in result, "Duplicate JSON member")
        result[name] = value
    return result


def decode(data):
    return json.loads(data.decode("utf-8"), object_pairs_hook=unique)


def read(path):
    info = path.lstat()
    limit = 256 * 1024 if path.suffix == ".json" else MAX_BYTES
    require(stat.S_ISREG(info.st_mode) and 0 < info.st_size <= limit and
            not getattr(info, "st_file_attributes", 0) & stat.FILE_ATTRIBUTE_REPARSE_POINT,
            "Missing, linked or oversized file " + path.name)
    with path.open("rb") as stream:
        data = stream.read(info.st_size + 1)
    require(len(data) == info.st_size, "File changed during read")
    return data


def digest(data):
    return hashlib.sha256(data).hexdigest()


def inventory(root, manifest):
    require(manifest["format"] == "origo.capture/1" and
            manifest["profile"] == "offscreen-clear/1", "Unsupported format or profile")
    require(re.fullmatch("[0-9a-f]{32}", manifest["packageId"]), "Invalid package identity")
    files = {}
    expected = []
    # Only open known basenames, even if a manifest supplies an absolute or escaping path.
    for key, name, encoding in FILES:
        data = read(root / name)
        files[key] = data
        expected.append(dict(id=key, path=name, encoding=encoding, bytes=str(len(data)),
                             sha256=digest(data)))
    same(manifest["artifacts"], expected, "artifact paths, lengths, encodings or hashes")
    same(manifest["run"], dict(scope="import", id=digest(files["receipt"])), "run identity")
    for key in ("receipt", "recipe", "native"):
        same(manifest[key], key, key + " reference")
    same(manifest["layout"], dict(format="RGBA8_UNORM", type="|u1", shape=[HEIGHT, WIDTH, 4],
                                  order="C", rowBytes=ROW, origin="top-left", range="full",
                                  colorSpace="linear"), "compact texture layout")
    return files


def check_source(report, recipe, text, strict):
    same(report["schemaVersion"], 3, "source version")
    same(report["readbackExitCode"], 0, "readback process")
    same(report["recipe"], dict(version=1, fixture="offscreen-clear/v1", sha256=RECIPE_SHA256),
         "recipe binding")
    same(report["setup"], recipe["setup"], "setup")
    device = report["device"]
    backend = device["backendKind"]
    require(backend in ("vulkan", "d3d12") and
            device["executionPath"] == report["executionPath"] == "manual", "Execution path")
    same(device["queueIndex"], 0, "queue")
    luid, uuid = device["luid"], device["uuid"]
    if backend == "vulkan":
        require(re.fullmatch(r"[0-9a-f]{8}(?:-[0-9a-f]{4}){3}-[0-9a-f]{12}", uuid), "UUID")
    if backend == "d3d12" or luid is not None:
        require(re.fullmatch("[0-9a-f]{16}", luid), "LUID")
    request = report["requestedAdapter"]
    require(request == "auto" or (uuid and request == uuid) or (luid and request == "luid:" + luid),
            "Requested adapter differs from native device")
    build = report["build"]
    require(build["executable"] and re.fullmatch("[0-9a-f]{64}", build["sha256"]), "Invalid build")
    native = [line.split(" ", 1)[1] for line in text.splitlines() if line.startswith("ORIGO_READBACK ")]
    same(native[0], " ".join(("device", backend, build["configuration"], uuid or "-", luid or "-",
                              device["name"])), "native device")
    details = {"runtime": {}, "detail": {}, "driver": {}}
    for line in native[1:-2]:
        group, key, value = line.split(" ", 2)
        require(key not in details[group], "Duplicate native metadata")
        details[group][key] = value
    for group, field in (("runtime", "instanceBackend"), ("detail", "backend"), ("driver", "driver")):
        same(device.get(field, {}), details[group], field)
    same(report["loader"]["log"], "loader.log" if backend == "vulkan" else "d3d12.log", "native log")
    check_teardown(text)
    validation = report["validation"]
    if validation == {"mode": "not-required", "status": "not-checked"}:
        require(not strict, "Strict validation evidence required")
        if backend == "vulkan":
            check_diagnostics(text)
    else:
        observed = (dict(mode="sync", status="passed", observedDeviceLayers=check_layers(text, "sync"))
                    if backend == "vulkan" else d3d12_evidence(text))
        require(observed["status"] == "passed", "Native validation failed")
        same(validation, observed, "native validation")
    return native[-2:]


def pixels(data, record, backend, index, point, offset, pitch, alignment):
    require(all(type(n) is int for n in (offset, pitch, alignment)) and
            0 < alignment <= 0xffffffff and not alignment & (alignment - 1) and
            0 <= offset < 2**64 and ROW <= pitch <= 0xffffffff and not pitch % alignment,
            "Invalid layout")
    if backend == "vulkan":
        require(not offset % 4 and not pitch % 4, "Vulkan texel alignment")
    else:
        require(offset and not offset % 512 and not pitch % 256, "D3D12 placed footprint")
    prefix = f"frame {index} {point} {WIDTH} {HEIGHT} RGBA8_UNORM {offset} {pitch} "
    require(record.startswith(prefix), "Native submission or layout mismatch")
    raw = bytes.fromhex(record[len(prefix):])
    require(offset + (HEIGHT - 1) * pitch + ROW <= len(raw), "Native range overflow")
    compact = b"".join(raw[start:start+ROW] for start in (offset + row*pitch for row in range(HEIGHT)))
    require(data == NPY + compact, "NPY header, shape, length or native pixel mismatch")
    return compact


def verify(root, strict):
    require(stat.S_ISDIR(root.lstat().st_mode), "Invalid package directory")
    manifest = decode(read(root / "manifest.json"))
    files = inventory(root, manifest)
    require(digest(files["recipe"]) == RECIPE_SHA256, "Unrecognized red/cyan recipe")
    recipe = decode(files["recipe"])
    report = decode(files["receipt"])
    for key in ("device", "build", "requestedAdapter", "validation"):
        same(manifest[key], report[key], key)
    native = check_source(report, recipe, files["native"].decode("utf-8", errors="replace"), strict)
    require(len(report["frames"]) == len(manifest["evidence"]) == len(COLORS), "Missing frame")
    previous = 0
    results = []
    for i, (name, expected) in enumerate(COLORS):
        frame = report["frames"][i]
        same(frame["clear"], recipe["steps"][i]["clear"], "clear command")
        require(frame["id"] == name and frame["artifact"] == name + ".npy", "Invalid frame binding")
        completion = frame["completion"]
        point = completion["value"]
        require(completion["queue"] == "graphics" and type(point) is int and previous < point < 2**64,
                "Invalid graphics point")
        previous = point
        offset, pitch = frame["offsetBytes"], frame["rowPitchBytes"]
        rgba = pixels(files[name], native[i], report["device"]["backendKind"], i, point,
                      offset, pitch, report["rowAlignment"])
        wrong = [j for j in range(WIDTH*HEIGHT) if rgba[4*j:4*j+4] != bytes(expected)]
        count = WIDTH * HEIGHT - len(wrong)
        comparison = dict(expectedRGBA8=expected, total=WIDTH*HEIGHT, matched=count)
        if wrong:
            j = wrong[0]
            comparison["firstMismatch"] = dict(x=j % WIDTH, y=j // WIDTH,
                                                actualRGBA8=list(rgba[4*j:4*j+4]))
        same(frame["comparison"], comparison, name + " comparison")
        same(manifest["evidence"][i], dict(id="readback-"+name, target="offscreen.color/1",
             step=name, source="gpu-readback", queue="graphics", point=str(point), artifact=name,
             offsetBytes=str(offset), rowPitchBytes=str(pitch), execution="complete",
             acquisition="available", coverage="complete",
             verification="content-error" if wrong else "passed"), name + " evidence")
        results.append(dict(step=name, point=str(point), **comparison))
    same(manifest["cutoff"], str(previous), "cutoff")
    passed = all("firstMismatch" not in item for item in results)
    require(report["status"] == ("passed" if passed else "failed") and
            (passed or report["stage"] == "cyan: compare" and "firstMismatch" not in results[0]),
            "Incorrect source status")
    return dict(packageId=manifest["packageId"], run=manifest["run"], device=report["device"]["name"],
                backend=report["device"]["backendKind"], validation=report["validation"]["mode"],
                cutoff=str(previous), evidence="complete", pixelsPassed=passed, frames=results)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("directory", type=Path)
    parser.add_argument("--strict-validation", action="store_true")
    args = parser.parse_args()
    start = time.perf_counter_ns()
    try:
        result = verify(args.directory, args.strict_validation)
    except (OSError, ValueError, LookupError, TypeError, AttributeError, RecursionError) as error:
        print(f"Rejected package: {error}", file=sys.stderr)
        return 1
    result["verifyUs"] = (time.perf_counter_ns() - start) // 1000
    print(json.dumps(result))
    return 0 if result["pixelsPassed"] else 3


if __name__ == "__main__":
    sys.exit(main())
