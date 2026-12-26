"""Verify a relocated test sample after the scene, device and producer have gone away."""

import argparse
import hashlib
import json
from pathlib import Path
import shutil
import subprocess
import tempfile

from viewer_test_support import PREFIX, require, verify_device
from work_reference import verify_details, verify_projection


# The first two submissions exercise rebinding. The last four form the override history.
SEQUENCES = range(1, 7)
CHECKPOINT = 3
EDITS = range(CHECKPOINT + 1, 7)
MAP_BYTES = 32


def produce():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("executable")
    parser.add_argument("backend", choices=("vulkan", "d3d12"))
    parser.add_argument("shaders")
    parser.add_argument("--adapter")
    parser.add_argument("--snapshots", type=Path)
    args = parser.parse_args()
    command = [args.executable, args.backend, args.shaders, "--bindings"]
    if args.snapshots:
        args.snapshots.mkdir(parents=True)
        command.append(args.snapshots.resolve())
    if args.adapter is not None:
        command.extend(("--adapter", args.adapter))
    result = subprocess.run(command,
                            stdout=subprocess.PIPE, stderr=subprocess.STDOUT, check=False)
    output = result.stdout.decode("utf-8", errors="replace")
    print(output, flush=True)
    result.check_returncode()
    records = [json.loads(line[len(PREFIX):]) for line in output.splitlines()
               if line.startswith(PREFIX)]
    if args.adapter is not None:
        device, = (row for row in records if row["event"] == "device")
        verify_device(device, args.backend, args.adapter)
    if args.snapshots:
        expected = {f"{phase}-{i}" for i in SEQUENCES for phase in ("early", "late")}
        require({p.parent.name for p in args.snapshots.glob("*/manifest.json")} == expected,
                "missing or unexpected frozen scene packages")
        for row in (entry for entry in records if entry["event"] == "publication"):
            for phase in ("early", "late"):
                package = args.snapshots / f"{phase}-{row['sequence']}"
                doc = json.loads((package / "execution.json").read_bytes())
                require(doc["publication"] == {k: str(row[k]) for k in ("scene", "sequence", "revision")}
                        and doc["primary"]["id"]["point"] == str(row["point"]),
                        "snapshot differs from the submitted scene")
    return records


def encode(value):
    return json.dumps(value, allow_nan=False, sort_keys=True).encode()


def store(directory, name, value):
    data = encode(value)
    (directory / name).write_bytes(data)
    return hashlib.sha256(data).hexdigest()


def save(directory, records):
    # These are independent test fixtures, not the execution snapshot format.
    def events(kind):
        return [row for row in records if row["event"] == kind]

    objects, = events("objects")
    publications = events("publication")
    work = events("geometry-work")
    edits = events("override-edit")
    require([p["sequence"] for p in publications] == list(SEQUENCES)
            and [w["sequence"] for w in work] == list(SEQUENCES)
            and len(edits) == len(EDITS), "missing or duplicate producer delivery")
    files = {"objects": objects, "publications": publications, "work": work}
    for row in work:
        files[f"inputs-{row['sequence']}"] = row.pop("bindingInputs")
    for sequence, event in zip(EDITS, edits):
        files[f"edit-{sequence}"] = event["edit"]
    hashes = {name: store(directory, name, data) for name, data in files.items()}
    store(directory, "hashes", hashes)


def check_consumption(objects, publication, inputs, work):
    sequence = work["sequence"]
    require(inputs["sequence"] == sequence and inputs["revision"] == work["revision"],
            "inputs from another publication")
    binding = inputs["binding"]
    geometry = objects["left" if sequence == 1 else "right"]
    override = {1: objects["b"], 4: objects["a"], 6: objects["b"]}.get(sequence)
    material = override or objects["a"]
    require(binding == dict(instance=objects["instance"], sectionIndex=1, geometry=geometry,
                            defaultMaterial=objects["a"], overrideMaterial=override,
                            effectiveMaterial=material), "wrong section binding")
    indices = [2, 3, 0] if sequence == 1 else [3, 0, 1]
    position = [1, 1, 0] if sequence == 1 else [-1, 1, 0]
    first = 1 if sequence == 1 else 2
    color = [1, 0, 0, 1] if material == objects["a"] else [0, 0, 1, 1]
    matrix = inputs["objectToWorld"]
    require(inputs["mapSlot"] == 1 and inputs["rasterEnabled"] is True
            and (inputs["firstTriangle"], inputs["triangleCount"]) == (first, 1)
            and inputs["indices"] == indices and inputs["position"] == position
            and inputs["linearRgba"] == color
            and matrix == [2, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, .5, -.25, -6, 1],
            "wrong geometry or material inputs")
    expected = None
    if publication["tableUploads"][3]:
        expected = dict(revision=work["revision"], slot=1, materialSlot=material["slot"],
                        materialGeneration=material["generation"], sizeBytes=MAP_BYTES)
    require(inputs["upload"] == expected, "wrong staged map update")

    # Every product and sum for these small dyadic values is exactly representable in FP32.
    local = inputs["position"] + [1]
    world = [sum(matrix[4 * col + row] * local[col] for col in range(4)) for row in range(4)]
    check = work["checks"][1]
    for key, role in (("instance", "instance"), ("geometry", "geometry"),
                      ("material", "effectiveMaterial")):
        actual = dict(scene=work["scene"], slot=check[key + "Slot"],
                      generation=check[key + "Generation"])
        require(actual == binding[role], f"wrong consumed {key}")
    require(check["sectionIndex"] == binding["sectionIndex"] and check["mapSlot"] == inputs["mapSlot"]
            and check["firstTriangle"] == inputs["firstTriangle"]
            and check["triangleCount"] == inputs["triangleCount"]
            and [check[f"index{i}"] for i in range(3)] == inputs["indices"]
            and check["localPosition"] == local and check["worldPosition"] == world,
            "consumption differs from published inputs")


def verify(directory):
    hashes = json.loads((directory / "hashes").read_bytes())

    def read(name):
        path = directory / name
        if not path.exists():
            return None
        data = path.read_bytes()
        require(hashlib.sha256(data).hexdigest() == hashes[name], f"digest mismatch for {name}")
        return json.loads(data)

    objects, publications, work = map(read, ("objects", "publications", "work"))
    scene = objects["instance"]["scene"]
    left, right = objects["left"], objects["right"]
    require(scene and all(objects[key]["scene"] == scene for key in ("left", "right", "a", "b"))
            and left["slot"] != right["slot"] and left["generation"] == right["generation"]
            and objects["a"] != objects["b"] and len(publications) == len(work) == len(SEQUENCES)
            and work[0]["list"] == work[1]["list"], "invalid rebind control")
    first_revision = publications[0]["revision"]
    require(first_revision > 0, "missing initial revision")
    point = 0
    consumption, history = [], []
    previous = None
    for sequence, p, w in zip(SEQUENCES, publications, work):
        revision = first_revision + (0, 1, 1, 2, 3, 4)[sequence - 1]
        require(p["scene"] == w["scene"] == scene and p["revision"] == w["revision"] == revision
                and p["sequence"] == w["sequence"] == w["observedSequence"] == sequence
                and point < p["point"] == w["point"], "mismatched submission")
        point = p["point"]
        tables = {1: [1, 2, 2, 2], 2: [1, 0, 0, 1], 6: [0, 0, 0, 1]}.get(sequence, [0] * 4)
        # Independent update strides and geometry streams (four FP32 positions plus indices).
        size = sum(n * stride for n, stride in zip(tables, (112, 64, 48, MAP_BYTES)))
        geometry = (4 * 3 + (6 if sequence == 1 else 9)) * 4 if sequence < CHECKPOINT else 0
        require(p["tableUploads"] == tables and p["tableBytes"] == size
                and p["scatter"] == sum(n > 0 for n in tables)
                and p["geometryUploads"] == int(geometry > 0) and p["geometryBytes"] == geometry,
                f"unexpected uploads at publication {sequence}")
        require(w["inspection"] == "Detailed" and w["frustumCulling"] is False
                and w["testedInstances"] == w["passedInstances"] == 1
                and w["effectiveCount"] == w["requestedCount"] == 2
                and w["materialMapCapacity"] == w["capacity"] == 2
                and not any(w[k] for k in ("overflow", "droppedCount", "invalidInputs",
                                           "invalidWorkItems", "numericFallbacks")), "invalid work")
        verify_projection(w)
        verify_details(w, 2, 2, {})
        inputs = read(f"inputs-{sequence}")
        if inputs is not None:
            check_consumption(objects, p, inputs, w)
            consumption.append(sequence)
        if sequence == CHECKPOINT and inputs:
            history.append(sequence)
            previous = inputs["binding"]["overrideMaterial"]
        if sequence in EDITS:
            edit = read(f"edit-{sequence}")
            if inputs and edit and history and history[-1] == sequence - 1:
                require(edit == dict(revision=revision, previousOverride=previous,
                                     binding=inputs["binding"]), "wrong accepted edit")
                previous = edit["binding"]["overrideMaterial"]
                history.append(sequence)
    return consumption, history


def challenge(directory):
    all_work, all_history = list(SEQUENCES), [CHECKPOINT, *EDITS]
    require(verify(directory) == (all_work, all_history), "incomplete original sample")
    for name, expected in (("inputs-2", ([1, 3, 4, 5, 6], all_history)),
                           ("edit-5", (all_work, [3, 4]))):
        path = directory / name
        saved = path.read_bytes()
        path.unlink()
        require(verify(directory) == expected, f"wrong coverage without {name}")
        path.write_bytes(saved)

    def reject(name, mutate, reason):
        path = directory / name
        saved = path.read_bytes()
        data = json.loads(saved)
        mutate(data)
        hashes = json.loads((directory / "hashes").read_bytes())
        hashes[name] = store(directory, name, data)
        store(directory, "hashes", hashes)
        try:
            verify(directory)
        except ValueError as error:
            require(str(error) == reason, f"unexpected rejection: {error}")
        else:
            raise ValueError(f"accepted {name} with a fresh digest")
        hashes[name] = store(directory, name, json.loads(saved))
        store(directory, "hashes", hashes)

    def stale_slot(data):
        data[1]["checks"][1]["geometrySlot"] = data[0]["checks"][1]["geometrySlot"]

    def wrong_index(data):
        data[1]["checks"][1]["index0"] -= 1

    def wrong_edit(data):
        data["previousOverride"] = None

    def wrong_input(data):
        data["indices"][0] -= 1

    def missing_upload(data):
        data["upload"] = None

    reject("work", stale_slot, "wrong consumed geometry")
    reject("work", wrong_index, "consumption differs from published inputs")
    reject("inputs-2", wrong_input, "wrong geometry or material inputs")
    reject("inputs-6", missing_upload, "wrong staged map update")
    reject("edit-5", wrong_edit, "wrong accepted edit")
    require(verify(directory) == (all_work, all_history), "sample restoration failed")
    print("Binding inputs verified after relocation: 6 publications, map bytes 0, 0, 32. "
          "Missing inputs-2 and edit-5 isolated. "
          "Rehashed slot, both indices, upload and override rejected.")


if __name__ == "__main__":
    records = produce()
    with tempfile.TemporaryDirectory() as root:
        # Release the producer directory before verifying an independent copy.
        # A rename can be denied on Windows while another process scans a new file.
        moved = Path(root) / "relocated"
        with tempfile.TemporaryDirectory() as source:
            save(Path(source), records)
            shutil.copytree(source, moved)
        challenge(moved)
