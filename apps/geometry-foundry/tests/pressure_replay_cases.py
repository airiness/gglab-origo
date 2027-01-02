"""Real pressure host on TestDevice. Scripted readbacks never qualify a GPU."""

from copy import deepcopy
import hashlib
import json
import math
from pathlib import Path
import shutil
import struct
import subprocess
import sys
import tempfile
from unittest.mock import patch

APP = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(APP / "tools"))
sys.path.insert(0, str(APP / "tests"))
from check_pressure import CASES, YAW, bits, check, floats
from visibility_cases import BLUE, geometry, make_work, raster
from compare_storm import compare, read
from pressure_window import EYE, camera, source, verify_image


def recipe(folder, extent):
    path = folder / "two.pressure"
    # Canonicalize the stock decimal recipe as LiveRecording.Save would.
    text = (APP / "recipes/two-cubes.txt").read_text().replace(" 0.26 ", " 0.26000000000000001 ")
    path.write_bytes(text.encode())
    plans = []
    for capacity, mode, uneven, defer in (
            (12, 2, False, True), (12, 2, False, False), (8, 2, True, False),
            (0, 2, True, False), (12, 1, False, False), (12, 0, True, False),
            (12, 2, True, False), (12, 2, False, False)):
        plans.append(dict(capacity=capacity, mode=mode, uneven=uneven, defer=defer,
                          object=2, section=1, follow=1))
    schedule = dict(recording=text, ticks=[1]*len(plans), extents=[extent]*len(plans),
                    pressure=dict(version=1, budget=1824, frames=plans))
    path.with_suffix(".pressure.views").write_bytes(json.dumps(schedule).encode())
    return path, plans


def words(*values):
    return struct.pack(f"<{len(values)}I", *values)


def simulated(plan, n, reverse):
    case = CASES["uneven" if plan["uneven"] else "two-cubes"]
    meshes, bindings = source(1, case)
    capacity = plan["capacity"]
    blocks = [[(i, j, 1, 1) for j in range(length)] for i, length in enumerate(case.lengths)]
    items = sum(blocks[::-1] if reverse else blocks, [])[:capacity]
    detailed = plan["mode"] == 2
    if detailed:
        yield b"".join(words(*item) for item in sum(blocks, [])).ljust(16*case.maps, b"\0")
        if capacity:
            yield b"".join(words(*item) for item in items).ljust(16*capacity, b"\0")
    dropped = case.demand-len(items)
    yield words(2, 2, case.demand, 0)
    yield words(case.demand, len(items), dropped, int(bool(dropped)))
    yield words(0, 0, n, 0)
    if detailed and capacity:
        checks = bytearray()
        for slot, face, _, _ in items:
            mesh = meshes[case.mesh(slot)]
            first, count, _ = mesh["sections"][face]
            indices = mesh["indices"][first*3:first*3+3]
            local = [*mesh["positions"][indices[0]], 0x3f800000]
            m, v = floats(bindings[slot]["transform"]), floats(local)
            world = [sum(m[4*c+r]*v[c] for c in range(4)) for r in range(4)]
            checks += words(slot, 1, face, 6*slot+face, case.mesh(slot), 1,
                            int(slot == face == 1), 1, first, count, *indices, 1, 0, 0, *local)
            checks += struct.pack("<4f", *world)
        yield checks.ljust(96*capacity, b"\0")


def image(plan):
    # Project the stock geometry, then rasterize triangles independently of the
    # reader's local-space ray tests. TestDevice supplies these bytes verbatim.
    case = CASES["uneven" if plan["uneven"] else "two-cubes"]
    meshes, edits = source(1, case)
    for mesh, half in zip(meshes, (.5, .375)):
        mesh["box"] = [bits(*([k]*3)) for k in (-half, half)]
    yaw = math.atan2(.7, 3.7)
    pitch = math.atan2(1.24, math.hypot(.7, 3.7))
    c, s, u, v = math.cos(yaw), math.sin(yaw), math.cos(pitch), math.sin(pitch)
    f = 1/math.tan(math.radians(47)/2)
    depth = math.sqrt(.7**2+1.24**2+3.7**2)
    clip = bits(f*c, -f*s*v, 0, -s*u, 0, f*u, 0, -v, -f*s, -f*c*v, 0, -c*u,
                0, -f*.26*u, .1, depth+.26*v)
    scene = dict(meshes=meshes, edits=edits, publications=[dict(worldToClip=clip)])
    triangles, _ = geometry(case, scene)
    lengths = [[part[1] for part in meshes[case.mesh(i)]["sections"]] for i in (0, 1)]
    work = make_work(lengths, [1, 0], plan["capacity"])
    data = raster(triangles, work)[1]
    clear = bytes([22, 28, 42, 255])
    return b"".join(clear if data[i:i+4] == BLUE else data[i:i+4] for i in range(0, len(data), 4))


def run(root, tag, mode="window", path="mesh", observe=True, *, deployment=None, saved=None):
    folder = root / tag
    inputs = root / (tag+"-inputs")
    inputs.mkdir()
    recording, plans = recipe(inputs, [64, 64])
    if mode in ("cancel", "reject"):
        plans = plans[:1]
    chunks = []
    for n, plan in enumerate(plans, 1):
        if observe and plan["mode"] and n != 2:  # second Detailed request exceeds held budget
            chunks.extend(simulated(plan, n, mode == "offscreen"))
        if mode == "offscreen":
            chunks.append(image(plan) if path == "mesh" else bytes([n, 0, 0, 255]) * 64**2)
    for i, data in enumerate(chunks):
        (inputs / str(i)).write_bytes(data)
    command = [sys.argv[1], deployment or sys.argv[2], saved or recording, folder, inputs, mode,
               path, "observe" if observe else "off"]
    if deployment:
        result = subprocess.run(command, capture_output=True)
        check(result.returncode != 0 and b"Unexpected deployed program digest" in result.stderr,
              "corrupt program was not rejected at load")
    else:
        subprocess.run(command, check=True)
    return folder


def records(folder):
    return [json.loads(line) for line in (folder / "journal.jsonl").read_bytes().splitlines()]


def reject(folder, reason):
    try:
        read(folder, hidden=True)
    except ValueError as error:
        check(reason in str(error), f"wrong rejection for {reason}: {error}")
        print("Rejected", reason)
    else:
        raise ValueError("accepted "+reason)


def narrow_images(folder):
    # Both cubes lie outside the sampled central strip at these aspect ratios.
    schedule = folder / "recording.txt.views"
    plan = json.loads(schedule.read_bytes())
    rows = records(folder)
    first = next(row for row in rows if row.get("output") == 1)
    journal = folder / "journal.jsonl"
    for width, height in ((4, 640), (640, 4), (1, 640), (640, 1), (1, 1)):
        extent = [width, height]
        plan["extents"] = [extent]*len(plan["ticks"])
        schedule.write_bytes(json.dumps(plan).encode())
        rows[0]["scheduleSha256"] = hashlib.sha256(schedule.read_bytes()).hexdigest()
        clear = bytes([22, 28, 42, 255])*width*height
        for row in rows:
            if "extent" in row:
                row["extent"] = extent
            if "file" in row:
                (folder / row["file"]).write_bytes(clear)
                row["sha256"] = hashlib.sha256(clear).hexdigest()
        for pixels in (clear, bytes([0, 255, 0, 255])*width*height, clear):
            (folder / first["file"]).write_bytes(pixels)
            first["sha256"] = hashlib.sha256(pixels).hexdigest()
            journal.write_bytes(b"".join(json.dumps(row).encode()+b"\n" for row in rows))
            if pixels == clear:
                read(folder, hidden=True)
            else:
                reject(folder, "Mesh pixel")

    # Aim the sole 1x1 ray at the top edge of A's +X face. The mask must
    # reject a comparison where every candidate sample lies on a seam.
    view = next(row for row in rows if row.get("sequence") == 1)
    x = CASES["two-cubes"].origins[0]
    edge = (x+.25*math.cos(YAW[0]), .26+.25, -.25*math.sin(YAW[0]))
    back = tuple(a-b for a, b in zip(EYE, edge))
    with patch("pressure_window.camera", return_value=(*camera()[:2], back)):
        try:
            verify_image(clear, view, None)
        except ValueError as error:
            check("no stable Mesh samples" in str(error), "unexpected seam rejection")
            print("Rejected empty stable mask")
        else:
            raise ValueError("accepted empty stable mask")
    read(folder, hidden=True)


def controls(root, window, output):
    damaged = root / "damaged"
    shutil.copytree(window, damaged)
    file = damaged / "journal.jsonl"
    original = file.read_bytes()
    other = records(output)
    rows = records(window)
    final = rows[0]["planned"]
    last = next(i for i, row in enumerate(rows) if row.get("sequence") == final)
    rows.insert(last, dict(acquire=1, after=final-1, generation=1))
    file.write_bytes(b"".join(json.dumps(row).encode()+b"\n" for row in rows))
    read(damaged, hidden=True)  # Legal skips before the first and last views.
    file.write_bytes(original)
    for reason, change in (
            ("version", lambda r, v, o, w: r[0]["pressure"].update(version=3)),
            ("acquire advanced", lambda r, v, o, w: r[1].update(after=1)),
            ("acquire after scheduled end", lambda r, v, o, w: r.insert(
                r.index(o[-1])+1, dict(acquire=0, after=final, generation=1))),
            ("acquire after scheduled end", lambda r, v, o, w: r.insert(
                -1, dict(acquire=0, after=final, generation=1))),
            ("output coverage", lambda r, v, o, w: r.insert(r.index(o[0])+1, o[0])),
            ("missing output", lambda r, v, o, w: r.remove(o[0])),
            ("missing output", lambda r, v, o, w: r.insert(r.index(v[0])+1, v[0])),
            ("scene execution", lambda r, v, o, w: v[1].update(execution=v[0]["execution"])),
            ("output execution", lambda r, v, o, w: o[0].update(
                execution=next(x["execution"] for x in other if "output" in x))),
            ("leased color", lambda r, v, o, w: v[1].update(color=v[0]["color"])),
            ("composite source", lambda r, v, o, w: o[2].update(source=o[0]["source"])),
            ("Mesh receipt", lambda r, v, o, w: v[3]["mesh"].update(indirectDraws=1)),
            ("Mesh receipt", lambda r, v, o, w: v[1]["mesh"].update(indirectDraws=0)),
            ("linear clear", lambda r, v, o, w: v[0]["pressure"].update(clear=bits(.006, .012, .024, 1))),
            ("view camera", lambda r, v, o, w: v[1]["pressure"]["camera"].__setitem__(0, 0)),
            ("light selection", lambda r, v, o, w: v[1].update(lit=True)),
            ("binding intervals", lambda r, v, o, w: v[2]["pressure"].update(
                bindings=v[0]["pressure"]["bindings"])),
            ("Work origin run", lambda r, v, o, w: w[0]["result"].update(run=other[0]["run"])),
            ("delivery order", lambda r, v, o, w: r.insert(r.index(w[0])+1, w[0])),
            ("unexpected pressure fields", lambda r, v, o, w: v[1].update(visibility="foreign.rgba")),
            ("window output fields", lambda r, v, o, w: o[0].update(file="color-1.rgba")),
            ("presentation", lambda r, v, o, w: o[1].update(present=2)),
            ("Present retries", lambda r, v, o, w: o[0].update(retries=True))):
        rows = records(damaged)
        change(rows, *[[x for x in rows if k in x] for k in ("sequence", "output", "work")])
        file.write_bytes(b"".join(json.dumps(row).encode()+b"\n" for row in rows))
        reject(damaged, reason)
        file.write_bytes(original)
        read(damaged, hidden=True)

    swapped = root / "foreign"
    shutil.copytree(output, swapped)
    for n, reason, data in ((4, "zero-capacity clear", bytes([13, 28, 42, 255])*64**2),
                            (1, "Mesh pixel", (output / "color-4.rgba").read_bytes()),
                            (4, "zero-capacity clear", (output / "color-1.rgba").read_bytes()),
                            (2, "incomplete replay image", b"short")):
        rows = deepcopy(other)
        name = f"color-{n}.rgba"
        (swapped / name).write_bytes(data)
        next(x for x in rows if x.get("output") == n)["sha256"] = hashlib.sha256(data).hexdigest()
        (swapped / "journal.jsonl").write_bytes(b"".join(json.dumps(row).encode()+b"\n" for row in rows))
        reject(swapped, reason)
        for item in (name, "journal.jsonl"):
            shutil.copyfile(output / item, swapped / item)
        read(swapped, hidden=True)
    with tempfile.TemporaryDirectory(dir=root) as scratch:
        narrow_images(shutil.copytree(output, Path(scratch) / "narrow"))


def main(root):
    print("Scripted TestDevice only. No GPU or desktop.")
    live = run(root, "live", "live")
    saved = live / "recording.txt"
    left = read(live, hidden=True)
    window = run(root, "window", saved=saved)
    output = run(root, "file", "offscreen", saved=saved)
    for folder in (window, output):
        print(compare(left, read(folder, hidden=True)))
    check(records(window)[1].get("acquire") == 0, "missing acquisition skip")
    first = next(x for x in records(window) if "output" in x)
    check(first["retries"] == 1, "missing Present retry")
    controls(root, window, output)
    for target in ("window", "offscreen"):
        for path, observe in (("direct", True), ("mesh", False)):
            folder = run(root, target+path, target, path, observe, saved=saved)
            print(compare(left, read(folder, hidden=True), not observe))
    # Project a Direct control to the old schema to exercise its evidence limit.
    legacy = root / "legacy"
    shutil.copytree(root / "windowdirect", legacy)
    rows = [r for r in records(legacy) if "acquire" not in r]
    rows[0].pop("hideControls")
    rows[0]["pressure"] = dict(version=1, maps=12, budget=1824)
    for row in rows:
        if "output" in row:
            row.update(ui=1)
            for k in ("execution", "source", "retries"):
                row.pop(k)
        if "sequence" in row and "pressure" in row:
            for k in ("execution", "color", "triangles", "lit"):
                row.pop(k)
            for k in ("camera", "projection", "clear"):
                row["pressure"].pop(k)
    (legacy / "journal.jsonl").write_text("\n".join(map(json.dumps, rows)))
    check(read(legacy)["pressure"]["version"] == 1, "legacy Direct projection")
    for mode in ("cancel", "reject"):
        partial = run(root, mode, mode, saved=saved)
        rows = records(partial)
        check(rows[-1]["status"] == "cancelled" and rows[-1]["sequence"] == 1 and
              sum("output" in r for r in rows) == int(mode == "cancel"), "unowned output")
        reject(partial, "unfinished run" if mode == "cancel" else "delivery order")
    deploy = root / "deploy"
    shutil.copytree(Path(sys.argv[2]) / "SceneShaders", deploy / "SceneShaders")
    (deploy / "SceneShaders/MeshVisibility.orsc").write_bytes(b"corrupt")
    run(root, "bad", deployment=deploy)
    print(compare(left, read(run(root, "recovered", saved=saved), hidden=True)))



if __name__ == "__main__":
    if len(sys.argv) == 4:
        destination = Path(sys.argv[3])
        destination.mkdir()
        main(destination)
    else:
        with tempfile.TemporaryDirectory() as tmp:
            main(Path(tmp))
