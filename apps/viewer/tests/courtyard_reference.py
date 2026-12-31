"""Independent first-triangle samples for fixed and interactive First World courtyard views."""

import math
from pathlib import Path
import sys

if Path(__file__).is_file() and "work_reference" not in sys.modules:
    from viewer_tools import require_tools
    require_tools("capture/work_reference.py")
from work_reference import require


SHOTS = {"overview": 0, "reverse": 2, "reverse-edited": 2}

# Each mesh section gives the triangle range, first triangle and first vertex.
# The torus starts its outward-facing band on the next major ring.
ANGLE = math.tau / 48
SECTIONS = (
    ((0, 2, (0, 1, 2), (-7, 0, 5)),),
    ((0, 64, (0, 32, 33), (1, -0.5, 0)),
     (64, 32, (64, 65, 66), (0, -0.5, 0)),
     (96, 32, (97, 99, 98), (0, 0.5, 0))),
    ((0, 1920, (20, 0, 1), (1.4 * math.cos(ANGLE), 0, 1.4 * math.sin(ANGLE))),),
    tuple((face * 2, 2, (face * 4, face * 4 + 1, face * 4 + 2), position)
          for face, position in enumerate(((0.7, -0.7, 0.7), (-0.7, -0.7, -0.7),
                                           (-0.7, 0.7, 0.7), (-0.7, -0.7, -0.7),
                                           (-0.7, -0.7, 0.7), (0.7, -0.7, -0.7)))),
    ((0, 960, (0, 1, 2), (0, -0.84, 0)),),
)

# Geometry, resolved materials (including overrides), translation, scale, yaw and tilt.
INSTANCES = (
    (0, (0,), (0, 0, 0), (1, 1, 1), 0, 0),
    (1, (1, 1, 2), (0, 0.65, -0.65), (1.12, 1.3, 1.12), 0, 0),
    (2, (5,), (0, 2.68, -0.65), (1, 1, 1), -10, 82),
    (1, (1, 1, 2), (-3.4, 0.38, -0.15), (1, 0.76, 1), 0, 0),
    (3, (3, 4, 4, 7, 3, 4), (-3.4, 1.51, -0.15), (1, 1.07, 1), 24, 0),
    (1, (1, 1, 2), (3.25, 0.52, -1.2), (1.05, 1.04, 1.05), 0, 0),
    (4, (6,), (3.25, 1.88, -1.2), (1, 1, 1), 0, 0),
    (3, (3, 4, 4, 7, 5, 4), (-1.9, 0.392, 2.15), (0.56,) * 3, -18, 0),
    (4, (4,), (2.55, 0.6048, 2), (0.72,) * 3, 0, 0),
)
FIXED = [{"instanceSlot": slot, "instanceGeneration": 1, "geometryGeneration": 1,
          "sectionIndex": section}
         for slot, instance in enumerate(INSTANCES) for section in range(len(instance[1]))]
AMBER = 4


def world_position(slot, position, phase, amber_translation):
    _, _, translation, scale, yaw, tilt = INSTANCES[slot]
    if slot == AMBER:
        yaw += 360 * phase / 16
        if amber_translation is not None:
            translation = amber_translation
    x, y, z = (a * b for a, b in zip(position, scale))
    a, b = math.radians(tilt), math.radians(yaw)
    y, z = y * math.cos(a) - z * math.sin(a), y * math.sin(a) + z * math.cos(a)
    x, z = x * math.cos(b) + z * math.sin(b), z * math.cos(b) - x * math.sin(b)
    return (x + translation[0], y + translation[1], z + translation[2], 1)


def verify_courtyard_data(data, shot):
    verify_pose(data, SHOTS[shot], (-3.4, 0.749, 1.85) if shot == "reverse-edited" else None)


def verify_pose(data, phase, amber_translation):
    require(data["testedInstances"] == data["passedInstances"] == len(INSTANCES)
            and data["requestedCount"] == len(FIXED),
            "expected all courtyard instances and sections")
    if "fixed" not in data:
        return
    require(data["fixed"] == FIXED, "wrong fixed instance, generation, map or section")
    for index, check in enumerate(data["checks"]):
        slot, section = check["instanceSlot"], check["sectionIndex"]
        geometry, materials, *_ = INSTANCES[slot]
        first, count, indices, local = SECTIONS[geometry][section]
        world = world_position(slot, local, phase, amber_translation)
        require(check["geometrySlot"] == geometry, f"wrong geometry in check[{index}]")
        if check["status"] == 6:  # SectionRange: the consumer stopped before resolving a material.
            require(not any(check[key] for key in ("mapSlot", "materialSlot", "materialGeneration",
                    "firstTriangle", "triangleCount", "index0", "index1", "index2"))
                    and check["localPosition"] == check["worldPosition"] == [0] * 4,
                    f"unexpected data after rejected section in check[{index}]")
            continue
        require(check["materialSlot"] == materials[section] and check["materialGeneration"] == 1
                and check["firstTriangle"] == first and check["triangleCount"] == count,
                f"wrong material or triangle in check[{index}]: {check}")
        actual = (check["index0"], check["index1"], check["index2"])
        if check["status"] == 11:  # IndexRange: the short block ends before the third index.
            require(actual == (indices[0], indices[1], 0)
                    and check["localPosition"] == check["worldPosition"] == [0] * 4,
                    f"wrong partial triangle in check[{index}]: {check}")
            continue
        require(actual == indices, f"wrong triangle indices in check[{index}]: {check}")
        for field, expected in (("localPosition", (*local, 1)), ("worldPosition", world)):
            require(all(math.isclose(a, b, abs_tol=2e-6) for a, b in zip(check[field], expected)),
                    f"check[{index}].{field}: expected {expected}, got {check[field]}")
