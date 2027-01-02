"""Check the two-cube fixture against independent masks and ordered work identities."""

import argparse
import json
from pathlib import Path
import struct


RED = bytes((255, 0, 0, 255))
BLUE = bytes((0, 0, 255, 255))
SIZE = 64
FACES = 6
CAPACITY = 2 * FACES
SLOTS = {"A": 691, "B": 184}
# First list produced, then list actually consumed. Only the stale case may differ.
CASES = {
    "A": ("A", "A"),
    "AOne": ("A", "A"),
    "B": ("B", "B"),
    "stale": ("B", "A"),
    "B2": ("B", "B"),
    "empty": ("", ""),
    "full": ("AB", "AB"),
    "overflow": ("A", "A"),
    "clamped": ("A", "A"),
    "restore": ("AB", "AB"),
}


def require(condition, message):
    if not condition:
        raise ValueError(message)


def members(objects):
    return [(SLOTS[obj], face, 1, 1) for obj in objects for face in range(FACES)]


def check_work(name, produced, work, args):
    items = members(produced)
    groups = len(items)
    dropped = FACES if name in ("overflow", "clamped") else 0
    expected = (groups + dropped, groups, dropped, int(dropped != 0), int(name != "A"), groups, 1, 1)
    actual = struct.unpack("<8I", args)
    require(actual == expected, f"{name} expected {expected}, got {actual}")
    require(len(work) == CAPACITY * 16, f"{name} list size")
    # The empty case has a deliberate, drawable sentinel outside the valid prefix.
    prefix = items or members("A")
    require(list(struct.iter_unpack("<4I", work[:16 * len(prefix)])) == prefix, f"{name} work order")
    return actual


def differences(mask, pixels):
    return [i for i, (ref, pixel) in enumerate(zip(mask, pixels, strict=True))
            if ref != "?" and pixel != (RED if ref == "R" else BLUE)]


def check(reference, output, mode):
    masks = {}
    for objects, stem in (("", "empty"), ("A", "A"), ("B", "B"), ("AB", "full")):
        mask = (reference / (stem + ".map")).read_text(encoding="ascii").strip()
        require(len(mask) == SIZE * SIZE and set(mask) <= set("RB?"), f"{stem} reference")
        masks[objects] = mask
    images = {}
    report = {}
    for name, (produced, consumed) in CASES.items():
        args = output / (name + ".args")
        work = output / (name + ".work")
        result = {}
        if mode == "color":
            require(not args.exists() and not work.exists(), f"{name} unexpected stats")
        else:
            result["words"] = check_work(name, produced, work.read_bytes(), args.read_bytes())
        rgba = (output / (name + ".rgba")).read_bytes()
        require(len(rgba) == SIZE * SIZE * 4, f"{name} RGBA size")
        pixels = [rgba[i:i + 4] for i in range(0, len(rgba), 4)]
        if mode == "identities":
            for index, (slot, face, _, _) in enumerate(members(consumed)):
                require(pixels[index] == struct.pack("<HBB", slot, face, 255), f"{name} marker {index}")
                require(masks[consumed][index] == "B", "marker overlaps geometry")
                pixels[index] = BLUE
            result["consumed"] = members(consumed)
        require(all(p in (RED, BLUE) for p in pixels), f"{name} unexpected color")
        wrong = differences(masks[produced], pixels)
        if name == "stale":
            require(wrong and not differences(masks["A"], pixels), "stale A was not detected")
        else:
            require(not wrong, f"{name} wrong stable pixel indices {wrong[:8]}")
        probes = [pixels[y * SIZE + x].hex() for x, y in ((14, 53), (42, 8))]
        require(probes == [(RED if obj in consumed else BLUE).hex() for obj in "AB"], f"{name} probes")
        images[name] = b"".join(pixels)
        report[name] = dict(result, red=pixels.count(RED), mismatches=len(wrong), probes=probes)
    for original, repeat in (("A", "AOne"), ("A", "stale"), ("A", "overflow"),
                             ("A", "clamped"), ("B", "B2"), ("full", "restore")):
        require(images[original] == images[repeat], f"{original} differs from {repeat}")
    return report, images


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("reference", type=Path)
    parser.add_argument("output", type=Path)
    parser.add_argument("mode", choices=["work", "identities", "color"])
    options = parser.parse_args()
    print(json.dumps(check(options.reference, options.output, options.mode)[0], indent=2))
