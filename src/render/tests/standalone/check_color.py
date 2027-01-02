"""Check the installed color application using independent linear RGBA8 expectations."""

import argparse
from pathlib import Path


RED = (255, 0, 0, 255)
GREEN = (0, 255, 0, 255)
BLUE = (0, 0, 255, 255)
BACKGROUND = (51, 102, 204, 153)
SWAPPED_BACKGROUND = (204, 102, 51, 153)
POINTS = ((40, 54), (88, 54), (40, 42), (88, 42), (0, 0))
PLAIN = (RED, RED, GREEN, BLUE, BACKGROUND)
PROCESSED = (BLUE, BLUE, GREEN, RED, SWAPPED_BACKGROUND)
WIDTH, HEIGHT = 128, 96


def check_pixels(path, expected):
    image = path.read_bytes()
    if len(image) != WIDTH * HEIGHT * 4:
        raise ValueError(f"{path.name}: wrong image size")
    for (x, y), color in zip(POINTS, expected):
        offset = 4 * (y * WIDTH + x)
        actual = tuple(image[offset:offset + 4])
        if actual != color:
            raise ValueError(f"{path.name}: pixel ({x}, {y}) {actual} expected {color}")
    # At depth four a square spans 24 pixels. Only its shared diagonal
    # can legally belong to either section. Test background and alpha too.
    lower, _, left, right, background = expected
    half = HEIGHT // 8
    for y in range(HEIGHT):
        for x in range(WIDTH):
            allowed = (background,)
            if HEIGHT // 2 - half <= y < HEIGHT // 2 + half:
                for center, upper in ((40, left), (88, right)):
                    if center - half <= x < center + half:
                        side = x + y + 1 - center - HEIGHT // 2
                        allowed = (lower, upper) if side == 0 else (lower if side > 0 else upper,)
            offset = 4 * (y * WIDTH + x)
            actual = tuple(image[offset:offset + 4])
            if actual not in allowed:
                raise ValueError(f"{path.name}: pixel ({x}, {y}) {actual} expected one of {allowed}")
    return image


def records(lines, tag):
    result = []
    for line in lines:
        if not line.startswith(tag + " "):
            continue
        fields = {}
        for pair in line.split()[1:]:
            name, value = pair.split("=")
            if name in fields:
                raise ValueError(f"Duplicate field {name}")
            fields[name] = value
        result.append(fields)
    return result


def verify(directory, diagnostics, mesh=False):
    images = [check_pixels(directory / f"{i}.rgba", values)
              for i, values in enumerate((PLAIN, PROCESSED, PLAIN), 1)]
    if images[0] != images[2]:
        raise ValueError("The disabled image changed")
    expected = bytearray(images[0])
    expected[0::4], expected[2::4] = expected[2::4], expected[0::4]
    if images[1] != expected:
        raise ValueError("The channel permutation did not preserve every pixel")

    check_receipts(directory, diagnostics, [False, True, False], mesh)


def version(value):
    resource, revision = map(int, value.split("/"))
    if resource < 0 or revision < 1:
        raise ValueError(f"Invalid attachment version {value}")
    return resource, revision


def check_receipts(directory, diagnostics, passes, mesh=False):
    lines = (directory / "scene.log").read_text(encoding="utf-8").splitlines()
    frames = records(lines, "frame")
    imports = records(lines, "consume")
    scenes = records(lines, "scene")
    draws = records(lines, "mesh")
    visibility = records(lines, "visibility")
    bounded = any("passCount" in trace for trace in visibility)
    count = len(passes)
    if len(draws) != count * mesh or len(visibility) != count * (mesh and diagnostics):
        raise ValueError("Unexpected Mesh selection or visibility receipt count")
    if len(frames) != count or len(imports) != count or len(scenes) != count * int(diagnostics):
        raise ValueError("Unexpected receipt count")
    if lines.count("shutdown=ok") != 1 or lines[-1] != "shutdown=ok":
        raise ValueError("Missing successful shutdown")
    completed = 0
    for i, (frame, sample) in enumerate(zip(frames, imports), 1):
        enabled = int(passes[i - 1])
        point = int(frame["point"])
        color = int(frame["color"])
        if not completed < point < int(frame["completed"]) or color <= 0:
            raise ValueError(f"Frame {i}: invalid publication")
        completed = int(frame["completed"])
        if (int(frame["sequence"]) != i or int(frame["scene"]) <= 0
                or frame["scene"] != frames[0]["scene"] or int(frame["revision"]) != 7
                or int(frame["enabled"]) != enabled or int(frame["diagnostics"]) != diagnostics
                or int(frame["producer"]) != point or int(frame["imported"]) != color):
            raise ValueError(f"Frame {i}: incorrect receipt")
        if (int(sample["sequence"]) != i or sample["sample"] != sample["source"] + "/0"
                or int(sample["lastUse"]) != completed or sample["range"] != "color:0+1:0+1"
                or int(sample["revision"]) != color or int(sample["state"]) != color):
            raise ValueError(f"Frame {i}: incorrect composite source")
        if mesh:
            draw = draws[i - 1]
            if (int(draw["sequence"]) != i or int(draw["capacity"]) != 4
                    or int(draw["indirect"]) != 1 or int(draw["direct"]) != 0
                    or int(draw["triangles"]) != 0 or int(draw["light"]) != 0
                    or int(draw["truncated"]) != 0 or int(draw["culling"]) != 1):
                raise ValueError(f"Frame {i}: wrong Mesh receipt")
        if diagnostics:
            scene = scenes[i - 1]
            sampled_count = int(mesh) + enabled
            if mesh:
                trace = visibility[i - 1]
                target, _ = version(trace["target"])
                resolved, _ = version(scene["geometry"])
                selected, _ = version(scene["selected"])
                producer, resolve = int(trace["producer"]), int(trace["resolve"])
                final = int(scene["producer"])
                if bounded and max(producer, resolve, final) >= int(trace.get("passCount", 0)):
                    raise ValueError(f"Frame {i}: producer outside scene graph")
                if (int(trace["sequence"]) != i or trace["target"] != trace["sampled"]
                        or trace["resolved"] != scene["geometry"]
                        or target in (resolved, selected) or (resolved != selected) != bool(enabled)
                        or min(producer, resolve, final) < 0 or producer in (resolve, final)
                        or (resolve != final) != bool(enabled) or trace["range"] != "color:0+1:0+1"):
                    raise ValueError(f"Frame {i}: wrong visibility or resolve source")
            if (int(scene["sequence"]) != i or scene["selected"] != scene["exported"]
                    or scene["lastDraw"] != scene["producer"] or int(scene["previous"]) + 1 != color
                    or (scene["geometry"] != scene["selected"]) != bool(enabled)
                    or int(scene["colors"]) != 1 + sampled_count
                    or int(scene["bindings"]) != sampled_count
                    or int(scene["transients"]) != sampled_count):
                raise ValueError(f"Frame {i}: incorrect scene export or color pass cost")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("directory", type=Path)
    parser.add_argument("--diagnostics", action="store_true")
    parser.add_argument("--mesh", action="store_true", help="Require unlit Mesh and visibility resolve")
    args = parser.parse_args()
    try:
        verify(args.directory, args.diagnostics, args.mesh)
    except (KeyError, ValueError, OSError) as error:
        parser.exit(1, f"{error}\n")
    print("Verified original, processed and restored RGBA8 colors and their producers")
