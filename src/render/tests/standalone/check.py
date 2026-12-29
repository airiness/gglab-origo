"""Verify one fresh standalone scene run without importing engine or test code."""

import argparse
from pathlib import Path


WIDTH, HEIGHT = 128, 96
BLACK = bytes((0, 0, 0, 255))
RED = bytes((255, 0, 0, 255))
GREEN = bytes((0, 255, 0, 255))
BLUE = bytes((0, 0, 255, 255))

# Revision, updates in SceneTable order, projected Right center, second section.
FRAMES = (
    (7, (2, 1, 3, 4), 88, BLUE),
    (8, (1, 0, 0, 0), 112, BLUE),
    (8, (0, 0, 0, 0), 112, BLUE),
    (9, (0, 0, 0, 1), 112, GREEN),
    (10, (1, 0, 0, 0), None, None),
)
# Fixed scatter ABI including each slot header.
UPDATE_BYTES = (112, 64, 48, 32)


def check_image(sequence, image, right, material):
    if len(image) != WIDTH * HEIGHT * 4:
        raise ValueError(f"frame {sequence}: wrong RGBA8 byte count {len(image)}")
    # At z = -4 with a 90 degree vertical field of view each meter spans 12 pixels.
    half = HEIGHT // 8
    for y in range(HEIGHT):
        for x in range(WIDTH):
            allowed = (BLACK,)
            for center, second in ((40, GREEN), (right, material)):
                if center is None or not center - half <= x < center + half:
                    continue
                if HEIGHT // 2 - half <= y < HEIGHT // 2 + half:
                    # Permit either adjacent triangle only on the shared diagonal.
                    side = x + y + 1 - center - HEIGHT // 2
                    allowed = (RED, second) if side == 0 else (RED if side > 0 else second,)
            start = (y * WIDTH + x) * 4
            pixel = image[start:start + 4]
            if pixel not in allowed:
                expected = " or ".join(color.hex() for color in allowed)
                raise ValueError(f"frame {sequence}: pixel ({x}, {y}) {pixel.hex()} expected {expected}")


def verify(directory, diagnostics):
    lines = (directory / "scene.log").read_text(encoding="utf-8", errors="replace").splitlines()
    frames = [line for line in lines if line.startswith("frame ")]
    if len(frames) != len(FRAMES) or lines.count("shutdown=ok") != 1 or lines[-1] != "shutdown=ok":
        raise ValueError("Expected five frames and a successful shutdown")
    scene = None
    color = completed = 0
    previous = None
    for sequence, (line, (revision, updates, right, material)) in enumerate(zip(frames, FRAMES), 1):
        data = {}
        for item in line.split()[1:]:
            key, value = item.split("=")
            if key in data:
                raise ValueError(f"frame {sequence}: duplicate {key}")
            data[key] = int(value)
        if scene is None:
            scene = data["scene"]
        if not scene or not color < data["color"] or not completed < data["point"] < data["completed"]:
            raise ValueError(f"frame {sequence}: invalid identity, stale color or unordered submission")
        color, completed = data["color"], data["completed"]
        draws = 4 if right else 2
        initial = sequence == 1
        expected = dict(sequence=sequence, scene=scene, revision=revision, imported=color,
                        producer=data["point"], diagnostics=int(diagnostics),
                        instances=updates[0], meshes=updates[1], materials=updates[2], mappings=updates[3],
                        tableBytes=sum(n * size for n, size in zip(updates, UPDATE_BYTES)),
                        draws=draws, triangles=draws, uploads=int(initial),
                        streams=(4 * 12 + 6 * 4) if initial else 0, sections=16 if initial else 0,
                        directory=32 if initial else 0, padding=8 if initial else 0,
                        clear=4096 if initial else 0)
        for key, value in expected.items():
            if data.get(key) != value:
                raise ValueError(f"frame {sequence}: {key}={data.get(key)} expected {value}")
        image = (directory / f"{sequence}.rgba").read_bytes()
        check_image(sequence, image, right, material)
        if sequence == 3 and previous != image:
            raise ValueError("Output changed without an edit")
        previous = image


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("directory", type=Path)
    parser.add_argument("--diagnostics", action="store_true")
    args = parser.parse_args()
    try:
        verify(args.directory, args.diagnostics)
    except (ValueError, KeyError, OSError) as error:
        parser.exit(1, f"{error}\n")
    print("Verified five scene publications and outputs")
