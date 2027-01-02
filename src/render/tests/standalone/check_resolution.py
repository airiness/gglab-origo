"""Check final RGBA8 pixels and their producers independently of the composition code."""

import argparse
from pathlib import Path

from check_color import BACKGROUND, BLUE, GREEN, RED, check_receipts, records


NATIVE = (1280, 720)
SMALL = (960, 540)
STANDARD = (800, 600)
BLACK = bytes((0, 0, 0, 255))


def check_step(path, target, left, width, *, encode=False, ramp=False):
    # Hard-coded reference samples for the two approved ratios. At 4/3 the
    # second pixel gets 5/8 of texel one. At 6/5 it gets 3/4 instead.
    weight = 0.75 if left else 0.625
    weights = [0, weight, 1]
    colors = [0, 188, 231] if encode else [0, round(204 * weight), 204]
    image = path.read_bytes()
    stride = 4 * target[0]
    if len(image) != stride * target[1]:
        raise ValueError(f"{path.name}: unexpected readback size")
    for y in range(target[1]):
        row = image[y * stride:(y + 1) * stride]
        end = left + width
        if y == 720:
            if row != BLACK * target[0]:
                raise ValueError(f"{path.name}: wrong bottom bar")
            continue
        if row[:4 * left] != BLACK * left or row[4 * end:] != BLACK * (target[0] - end):
            raise ValueError(f"{path.name}: wrong side bars at row {y}")
        v = min(y, 2)
        for u, count in enumerate((1, 1, width - 2)):
            alpha = round(255 * weights[u] * weights[v]) if ramp else 255
            expected = bytes((colors[u], colors[v], 99 if encode else 32, alpha))
            start = 4 * (left + u)
            run = row[start:start + 4 * count]
            if run != expected * count:
                for index, actual in enumerate(run):
                    if abs(actual - expected[index % 4]) > 1:
                        raise ValueError(f"{path.name}: pixel ({left + u + index // 4},{y}) "
                                         f"channel {index % 4} = {actual}, expected {tuple(expected)}")


def verify(directory, diagnostics):
    lines = (directory / "scene.log").read_text(encoding="utf-8").splitlines()
    sizes = [(source, NATIVE) for source in
             (NATIVE, SMALL, NATIVE, SMALL, SMALL, SMALL, STANDARD)]
    sizes.extend([(SMALL, (1281, 720)), (SMALL, (1280, 721))])
    check_receipts(directory, diagnostics, [i >= 4 for i in range(1, len(sizes) + 1)])
    layouts = records(lines, "layout")
    if len(layouts) != len(sizes):
        raise ValueError("Missing or duplicate layouts")
    for i, (layout, (source, target)) in enumerate(zip(layouts, sizes), 1):
        if (int(layout["sequence"]) != i or layout["source"] != "%dx%d" % source
                or layout["target"] != "%dx%d" % target or int(layout["pitch"]) < 4 * target[0]
                or int(layout["fit"]) != (i != 1) or int(layout["srgb"]) != (i == 5)):
            raise ValueError(f"Frame {i}: incorrect composition")
        path = directory / f"{i}.rgba"
        if i <= 3:
            image = path.read_bytes()
            if len(image) != 4 * 1280 * 720:
                raise ValueError(f"Frame {i}: wrong target")
            # Two unit-half-width squares at z=-4, vertical field of view 90 degrees.
            points = [(460, 405), (820, 405), (460, 315), (820, 315), (0, 0)]
            for (x, y), expected in zip(points, (RED, RED, GREEN, BLUE, BACKGROUND)):
                offset = 4 * (y * 1280 + x)
                if tuple(image[offset:offset + 4]) != expected:
                    raise ValueError(f"Frame {i}: wrong geometry color at ({x},{y})")
            if i == 3 and image != (directory / "1.rgba").read_bytes():
                raise ValueError("Restored native output differs from exact composition")
        else:
            left, width = (160, 960) if i == 7 else (0, 1280)
            check_step(path, target, left, width, encode=i == 5, ramp=i == 6)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("directory", type=Path)
    parser.add_argument("--diagnostics", action="store_true")
    args = parser.parse_args()
    try:
        verify(args.directory, args.diagnostics)
    except (KeyError, ValueError, OSError) as error:
        parser.exit(1, f"{error}\n")
    print("Verified nine compositions, their producers, complete step images and native recovery")
