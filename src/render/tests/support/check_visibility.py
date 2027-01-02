"""Offline checks of the shader wire format and a clipped work prefix. No device is used."""

from functools import lru_cache
import itertools
import math
from pathlib import Path
import re
import struct
from typing import NamedTuple
import unittest

from visibility_identity import (Binding, CreationKeys, Frame, Handle, Hit, Source, aligned, check,
                                 compare_group_members, compare_runs, decode, match, validate_groups,
                                 validate_keys, verify_group_markers, verify_visibility)


SHADERS = Path(__file__).resolve().parents[2] / "shaders"
WORD = struct.Struct("<I")
FLOAT = struct.Struct("<f")
BACKGROUND = 0xffffffff
TRIANGLES_PER_GROUP = 16
LOCAL_BITS = 7
SIZE = 64
STABLE_DISTANCE = 1 / 16  # pixels from any projected triangle edge
TRIANGLES_PER_FACE = 2
CUT_SECTIONS = 2


def fp32(value):
    return FLOAT.unpack(FLOAT.pack(value))[0]


def source(name):
    text = (SHADERS / name).read_text(encoding="utf-8")
    return re.sub(r"\s+", "", re.sub(r"//[^\n]*|/\*.*?\*/", "", text, flags=re.S))


def channel_shifts(writer, reader):
    """Extract both sets of shifts independently. Equal but swapped channels must fail."""
    encode = re.search(
        r"returnfloat4\(uint4\(code,code>>(\d+),code>>(\d+),code>>(\d+)\)&255u\)/255\.0;",
        writer)
    decode = re.search(
        r"letcode=bytes\.x\|\(bytes\.y<<(\d+)\)\|\(bytes\.z<<(\d+)\)\|\(bytes\.w<<(\d+)\);",
        reader)
    if not encode or not decode:
        raise ValueError("Unknown visibility byte packing or unpacking")
    return tuple((0, *map(int, match.groups())) for match in (encode, decode))


def check_channels(writer, reader):
    encode, decode = channel_shifts(writer, reader)
    for channel in range(4):
        for byte in range(256):
            # Exercise every component independently, including carry into its next neighbor.
            word = (byte << (8 * channel)) | ((1 << (8 * channel)) - 1)
            normalized = [fp32(((word >> shift) & 255) / 255) for shift in encode]
            rgba = bytes(round(fp32(value * 255)) for value in normalized)
            if rgba != WORD.pack(word):
                raise ValueError("Wrong byte order on write")
            actual = 0
            for value, shift in zip(rgba, decode):
                actual |= value << shift
            if actual != word:
                raise ValueError("Wrong byte order on read")


# One cube of side 0.5 m at x=0.625 m, two metres down the camera's negative Z axis.
# Its Y translation cancels the camera height. Intersect local face planes directly.
YAW = math.tau * 3435967894806604 / (1 << 53)
C, S = fp32(0.5 * math.cos(YAW)), fp32(0.5 * math.sin(YAW))
X = 0.625
# Normal, horizontal and vertical unit axes, expressed as signed one-based axis indices.
FACES = ((1, -3, 2), (-1, 3, 2), (2, 1, -3), (-2, 1, 3), (3, 1, 2), (-3, -1, 2))


def axis(vector, direction):
    return vector[abs(direction) - 1] * (1 if direction > 0 else -1)


def intersections(x, y, center=X, c=C, s=S):
    half = SIZE / 2
    dx, dy = (x + 0.5 - half) / half, (half - y - 0.5) / half
    determinant = c * c + s * s
    origin = ((-center * c - 2 * s) / determinant, 0, (2 * c - center * s) / determinant)
    ray = ((dx * c + s) / determinant, 2 * dy, (dx * s - c) / determinant)
    hits = []
    for face, (normal, right, up) in enumerate(FACES):
        t = (0.5 - axis(origin, normal)) / axis(ray, normal)
        point = [o + t * d for o, d in zip(origin, ray)]
        u, v = axis(point, right), axis(point, up)
        if t > 0 and max(abs(u), abs(v)) <= 0.5:
            hits.append((t, TRIANGLES_PER_FACE * face + int(v > u)))
    return [number for _, number in sorted(hits)]


def edges():
    for normal, right, up in FACES:
        corners = []
        for u, v in ((-1, -1), (1, -1), (1, 1), (-1, 1)):
            axes = {abs(a): math.copysign(0.5, a) * sign
                    for a, sign in ((normal, 1), (right, u), (up, v))}
            x, y, z = axes[1], axes[2], axes[3]
            depth = 2 + S * x - C * z
            corners.append(((1 + (X + C * x + S * z) / depth) * SIZE / 2,
                            (1 - 0.5 * y / depth) * SIZE / 2))
        for a, b in ((0, 1), (1, 2), (2, 3), (3, 0), (0, 2)):
            yield corners[a], corners[b]


def stable(x, y, segments):
    for (ax, ay), (bx, by) in segments:
        dx, dy = bx - ax, by - ay
        px, py = x + 0.5 - ax, y + 0.5 - ay
        t = min(1, max(0, (px * dx + py * dy) / (dx * dx + dy * dy)))
        if math.hypot(px - t * dx, py - t * dy) < STABLE_DISTANCE:
            return False
    return True


# Frozen creation records differ across Runs. Neither a slot nor its generation is portable.
class Scene(NamedTuple):
    instances: tuple
    cube: Handle
    bases: tuple
    paints: tuple

    def keys(self):
        return CreationKeys(dict(zip(self.instances, ((0, 1, 0), (0, 2, 0)))),
                            {self.cube: "unit cube, six sections"},
                            dict(zip(self.paints, ("default red", "override green"))))

    def binding(self, actor, face):
        return Binding(self.instances[actor], self.cube, face, self.bases[actor] + face,
                       self.paints[int((actor, face) == (1, 1))], 2 * face, 2)


FIRST = Scene((Handle(0, 1), Handle(1, 1)), Handle(0, 1), (0, 6),
              (Handle(0, 1), Handle(1, 1)))
REUSED = Scene((Handle(1, 8), Handle(0, 3)), Handle(1, 4), (6, 0),
               (Handle(1, 9), Handle(0, 5)))
RED, GREEN, BLUE = (bytes((*rgb, 255)) for rgb in ((255, 0, 0), (0, 255, 0), (0, 0, 255)))
FRAME = Frame("first", 1, (1 << 32) - 1, 2, 1, 15, (1, 37))
FACES_PER_CUBE = len(FACES)
CAPACITY = 2 * FACES_PER_CUBE
A_YAW = math.tau * 2688133479351102 / (1 << 53)
POSES = ((-X, fp32(0.5 * math.cos(A_YAW)), fp32(0.5 * math.sin(A_YAW))), (X, C, S))
# Original face corners in submission order. The fixture projects indexed triangles,
# independently of the oracle's ray/plane intersections.
CORNERS = ("+-+ +-- ++- +++", "--- --+ -++ -+-", "-++ +++ ++- -+-",
           "--- +-- +-+ --+", "--+ +-+ +++ -++", "+-- --- -+- ++-")
POINTS = [tuple(0.5 if sign == "+" else -0.5 for sign in corner)
          for face in CORNERS for corner in face.split()]


@lru_cache(maxsize=None)
def ray_image(scene, prefix, colors=(RED, GREEN)):
    retained = {(binding.instance, binding.section) for binding in prefix}
    pixels = []
    for y in range(SIZE):
        for x in range(SIZE):
            # The two projected cubes occupy disjoint halves of the image.
            actor = int(x >= SIZE // 2)
            hits = intersections(x, y, *POSES[actor])
            hit = None
            color = BLUE
            for triangle in hits:
                face = triangle // TRIANGLES_PER_FACE
                if (scene.instances[actor], face) in retained:
                    hit = Hit(scene.binding(actor, face), triangle)
                    # The resolve writes opaque alpha even when the material has another alpha.
                    color = colors[int(actor == 1 and face == 1)][:3] + b"\xff"
                    break
            pixels.append(((hit, color),))
    return tuple(pixels)


def reference(scene, passing, capacity, *, colors=(RED, GREEN)):
    check(len(colors) == 2 and all(type(c) is bytes and len(c) == 4 for c in colors),
          "expected two RGBA8 materials")
    choices = {}
    for order in itertools.permutations(passing):
        prefix = tuple(scene.binding(actor, face) for actor in order
                       for face in range(FACES_PER_CUBE))[:capacity]
        choices[prefix] = ray_image(scene, prefix, tuple(colors))
    return choices


def mixed_reference(instance, geometry, paints, *, capacity, passing=True, mapping_base=0):
    """The original mixed grid has no edits or horizontal camera motion."""
    return dynamic_reference(instance, geometry, paints, capacity=capacity, passing=passing,
                             mapping_base=mapping_base)


def dynamic_reference(instance, geometry, paints, *, capacity, passing, swapped=False, shift_x=0,
                      override=False, colors=(RED, GREEN), mapping_base=0):
    """Predict the ordered work prefix and its pixels from the frozen creation and edit plan.

    Capacity counts sections. shift_x is signed in pixels, positive to the right. Passing
    includes conservative work even when the projection misses the entire viewport.
    """
    check(capacity >= 0 and mapping_base >= 0 and type(shift_x) is int, "mixed dimensions")
    check(len(paints) == 2 and paints[0] != paints[1], "mixed paints")
    check(len(colors) == 2 and all(type(c) is bytes and len(c) == 4 for c in colors),
          "expected two RGBA8 materials")
    sections = ((0, 1, 0), (1, 33, 0 if override else 1), (34, 2, 0))
    retained = sections[:capacity] if passing else ()
    prefix = tuple(Binding(instance, geometry, i, mapping_base + i, paints[paint], first, count)
                   for i, (first, count, paint) in enumerate(retained))
    pixels = [((None, BLUE),)] * (SIZE * SIZE)
    # The three vertices in each 8px cell are (0,0), (0,6), (5,0). Test pixel centers
    # with doubled integers. The minimum distance to the diagonal is 0.5 / sqrt(61).
    for binding in prefix:
        rgba = colors[sections[binding.section][2]][:3] + b"\xff"
        for triangle in range(binding.first, binding.first + binding.count):
            # Exchanging index triplets moves the cells, not the standard triangle IDs.
            cell = 34 - triangle if swapped and triangle in (0, 34) else triangle
            row, column = divmod(cell, 6)
            left, top = 8 + 8 * column + shift_x, 8 + 8 * row
            for y in range(6):
                for x in range(5):
                    if 0 <= left + x < SIZE and 6 * (2 * x + 1) + 5 * (2 * y + 1) < 2 * 5 * 6:
                        index = (top + y) * SIZE + left + x
                        pixels[index] = ((Hit(binding, triangle), rgba),)
    return {prefix: tuple(pixels)}


RIGHT_CAMERA = struct.Struct("<16f")
WORLD_TO_CLIP = (1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 0, -1, 0, -0.26, 0.1, 2)
RIGHT_PROBES = ((40, 32), (38, 32), (45, 32))


@lru_cache(maxsize=1)
def right_mask():
    """Fix the mask from all projected B edges before accessing a capture."""
    segments = tuple(edges())
    return frozenset((x, y) for y in range(SIZE) for x in range(SIZE) if stable(x, y, segments))


def verify_right_sequence(steps, *, scene=FIRST, keys=None):
    """Verify one continuous right-view run. Only compare colors for an unobserved triplet.

    Each step supplies (Frame, process/session key, worldToClip bytes, capacity, verified hits
    or None, linear color bytes). The recorder must attest to the session and capture sources.
    Supply the frozen scene and creation/version keys independently of the verified hits.
    """
    mask = right_mask()
    ordered = (*RIGHT_PROBES, *sorted(mask.difference(RIGHT_PROBES)))
    steps = tuple(steps)
    match(len(steps), 3, "right sequence length")
    first, session, camera, _, first_hits, _ = steps[0]
    check(first.run and session, "missing Run or session")
    check(type(camera) is bytes and len(camera) == RIGHT_CAMERA.size and
          all(abs(a - b) < 1e-6 for a, b in zip(RIGHT_CAMERA.unpack(camera), WORLD_TO_CLIP)),
          "right camera")
    seen = set()
    previous = 0
    defaults = scene.keys()
    if keys is None:
        keys = defaults
    validate_keys(keys)
    for expected, table in zip(defaults, keys):
        check(expected.keys() <= table.keys(), "right creation key")
    for i, (step, limit) in enumerate(zip(steps, (CAPACITY, CUT_SECTIONS, CAPACITY))):
        frame, owner, transform, capacity, hits, color = step
        match((frame.run, owner, frame.scene, frame.view, frame.revision),
              (first.run, session, first.scene, first.view, first.revision), "right scope")
        match(transform, camera, "right camera")
        match(capacity, limit, "right capacity")
        match(frame.publication, first.publication + i, "right publication")
        queue, point = frame.submission
        check(queue == first.submission[0] and point > previous, "right submission")
        previous = point
        match(hits is None, first_hits is None, "right observation")
        if hits is not None:
            check(frame.execution and frame.execution not in seen, "right execution")
            seen.add(frame.execution)
            check(mask <= hits.keys(), "right stable pixel mask")
        check(type(color) is bytes and len(color) == SIZE * SIZE * 4, "right color bytes")
        # With only B passing, the legal prefix is unique even at C=2.
        image, = reference(scene, (1,), limit).values()
        for xy in ordered:
            x, y = xy
            index = y * SIZE + x
            (expected, rgba), = image[index]
            match(color[4 * index:4 * index + 4], rgba, f"right color {xy}")
            if hits is not None:
                match(hits[xy], aligned(expected, keys), f"right identity {xy}")


def draw_fixture(order, maps, scene):
    # Encode the generated work in its own group order. No expected hit enters this path.
    vb = bytearray(b"\xff" * (4 * SIZE * SIZE))
    colors = bytearray(BLUE * (SIZE * SIZE))
    depth = [0.0] * (SIZE * SIZE)
    for group, (actor, face) in enumerate(order):
        center, c, s = POSES[actor]
        corners = []
        for x, y, z in POINTS[4 * face:4 * face + 4]:
            w = 1 / (2 + s * x - c * z)
            corners.append(((1 + (center + c * x + s * z) * w) * SIZE / 2,
                            (1 - y * w / 2) * SIZE / 2, w))
        color = maps[scene.bases[actor] + face]
        for local, indices in enumerate(((0, 1, 2), (0, 2, 3))):
            (ax, ay, az), (bx, by, bz), (cx, cy, cz) = (corners[i] for i in indices)
            area = (by - cy) * (ax - cx) + (cx - bx) * (ay - cy)
            for y in range(math.floor(min(ay, by, cy)), math.ceil(max(ay, by, cy))):
                for x in range(math.floor(min(ax, bx, cx)), math.ceil(max(ax, bx, cx))):
                    dx, dy = x + 0.5 - cx, y + 0.5 - cy
                    a = ((by - cy) * dx + (cx - bx) * dy) / area
                    b = ((cy - ay) * dx + (ax - cx) * dy) / area
                    z = a * az + b * bz + (1 - a - b) * cz
                    pixel = y * SIZE + x
                    if min(a, b, 1 - a - b) >= 0 and z > depth[pixel]:
                        depth[pixel] = z
                        WORD.pack_into(vb, pixel * 4, (group << LOCAL_BITS) | local)
                        colors[pixel * 4:pixel * 4 + 4] = color
    return bytes(vb), bytes(colors)


def cube_storage(generation):
    positions = b"".join(struct.pack("<3f", *p) for p in POINTS)
    indices = b"".join(WORD.pack(i * 4 + j) for i in range(6) for j in (0, 1, 2, 0, 2, 3))
    sections = b"".join(struct.pack("<2I", first, 2) for first in range(0, 12, 2))
    block = positions + indices + sections
    # Keep a second, equally valid slot with the same generation and identical geometry.
    directory = b"".join(struct.pack("<8I", generation, 64 + i * len(block), len(block), 1,
                                     0, len(positions), 0, len(positions) + len(indices))
                         for i in range(2))
    return directory + block * 2


def rows(records):
    return b"".join(struct.pack("<4I", *row) for row in records)


def capture(scene, frame, order, capacity, reverse, *, palette=(RED, GREEN), enabled=True):
    """Synthetic little-endian input bytes only. No GPU result is implied."""
    draws = [(actor, face) for actor in order for face in range(6)][:capacity]
    group_order = list(range(len(draws)))
    if reverse:
        group_order.reverse()
    requested, count = 6 * len(order), len(draws)
    files = {"bucket.bin": rows([(requested, count, requested - count, int(requested > count))]),
             "items.bin": rows((scene.instances[a].slot, face, scene.instances[a].generation,
                                scene.cube.generation) for a, face in draws)
             + bytes((capacity - count) * 16)}
    # The binding survives changes to the value, including two equal colors.
    mapping = [0] * CAPACITY
    mapping[scene.bases[1] + 1] = 1
    colors = [palette[index][:3] + b"\xff" for index in mapping]
    files["visibility.rgba"], files["color.rgba"] = draw_fixture(
        [draws[i] for i in group_order], colors, scene)
    if not capacity or not enabled:
        return files

    instances = [None, None]
    for i, instance in enumerate(scene.instances):
        center, c, s = POSES[i]
        if i not in order:
            center = 7 + i
        instances[instance.slot] = struct.pack(
            "<4I16f4I", instance.generation, *scene.cube, 1,
            c, 0, -s, 0, 0, 0.5, 0, 0, s, 0, c, 0, center, 0.26, 0, 1, scene.bases[i], 0, 0, 0)
    files["instances.bin"] = b"".join(instances)
    files["geometryData.bin"] = cube_storage(scene.cube.generation)
    files["geometries.bin"] = struct.pack("<4I8f", scene.cube.generation, 24, 12, 6,
                                          -0.5, -0.5, -0.5, 0, 0.5, 0.5, 0.5, 0) * 2
    files["materialMaps.bin"] = rows((*scene.paints[index], 0, 0) for index in mapping)
    materials = [None, None]
    for paint, color in zip(scene.paints, palette):
        materials[paint.slot] = struct.pack("<4I4f", paint.generation, 0, 0, 0,
                                            *(v / 255 for v in color))
    files["materials.bin"] = b"".join(materials)
    files["groups.bin"] = rows((i, 0, 2, 0) for i in group_order) + bytes((CAPACITY - count) * 16)
    files["header.bin"] = rows([(count, 0, frame.publication & 0xffffffff,
                                 frame.publication >> 32)])
    return files


def replace_word(raw, offset, value):
    copy = bytearray(raw)
    WORD.pack_into(copy, offset, value)
    return bytes(copy)


class Trial:
    def __init__(self, order=(0, 1), capacity=8, *, reverse=False, scene=FIRST, frame=FRAME,
                 palette=(RED, GREEN), enabled=True):
        self.frame = frame
        self.verifier = verify_visibility
        self.files = capture(scene, frame, order, capacity, reverse,
                             palette=palette, enabled=enabled)
        # Pin producer ranges independently of observed lengths, including cleared tails.
        self.sources = {
            "bucket.bin": Source(0, 1, 0, 16), "items.bin": Source(1, 1, 0, 16 * capacity),
            "groups.bin": Source(2, 1, 0, 16 * CAPACITY), "header.bin": Source(3, 1, 0, 16),
            "instances.bin": Source(4, 1, 0, 2 * 96), "geometries.bin": Source(5, 1, 0, 2 * 48),
            "materialMaps.bin": Source(6, 1, 0, 16 * CAPACITY),
            "materials.bin": Source(7, 1, 0, 2 * 32),
            "geometryData.bin": Source(8, 1, 0, 2 * (32 + 24 * 12 + 36 * 4 + 6 * 8)),
            "visibility.rgba": Source(9, 1, 0, SIZE * SIZE * 4),
            "color.rgba": Source(10, 1, 0, SIZE * SIZE * 4)}
        self.options = dict(capacity=capacity, requested=len(order) * FACES_PER_CUBE,
                            group_capacity=CAPACITY if capacity and enabled else 0,
                            extent=(SIZE, SIZE), keys=scene.keys(),
                            references=reference(scene, sorted(order), capacity, colors=palette),
                            material_colors=dict(zip(scene.paints, palette)))

    def verify(self, *, changes=None, observed=None, sources=None, **options):
        def read(name):
            return ((observed or self.frame), (sources or self.sources)[name],
                    (changes or {}).get(name, self.files[name]))

        return self.verifier(self.frame, self.sources, read, **{**self.options, **options})


def marker_trial(order=(1,), capacity=CAPACITY, *, reverse=False, scene=FIRST, frame=FRAME):
    """Build an isolated CPU fixture directly from the cube recipe, without reading the tables."""
    trial = Trial(order, capacity, reverse=reverse, scene=scene, frame=frame)
    trial.verifier = verify_group_markers
    del trial.options["extent"]
    for name in ("visibility.rgba", "color.rgba"):
        del trial.files[name], trial.sources[name]
    count = min(len(order) * FACES_PER_CUBE, capacity)
    image = bytearray(SIZE * SIZE * 4)
    for g in range(count):
        owner = count - 1 - g if reverse else g
        actor, section = divmod(owner, FACES_PER_CUBE)
        instance = scene.instances[order[actor]]
        struct.pack_into("<12I", image, g * SIZE * 4,
                         g + 1, owner, 0, TRIANGLES_PER_FACE, 0, instance.slot, section,
                         instance.generation, scene.cube.generation, count,
                         frame.publication & 0xffffffff, frame.publication >> 32)
    trial.files["markers.rgba"] = bytes(image)
    trial.files["arguments.bin"] = struct.pack("<3I", count, 1, 1)
    trial.sources["markers.rgba"] = Source(11, 1, 0, SIZE * SIZE * 4)
    trial.sources["arguments.bin"] = Source(12, 1, 0, 12)
    return trial


def version_keys(scene, cube_version=1, base_revision=1):
    return CreationKeys(scene.keys().instances, {scene.cube: ("cube", cube_version)},
                        {scene.paints[0]: ("base", base_revision),
                         scene.paints[1]: ("override", 1)})


def grid_storage(*, second=False):
    # Unproject the submitted vertex recipe at depth 2. Each triangle has its own vertices.
    vertices = bytearray()
    for y in range(8, 56, 8):
        for x in range(8, 56, 8):
            for u, v in ((x, y), (x, y + 6), (x + 5, y)):
                vertices.extend(struct.pack("<3f", (u - 32) / 16, (32 - v) / 16, 0))
    indices = struct.pack("<108I", *range(108))
    ranges = struct.pack("<6I", 0, 1, 1, 33, 34, 2)
    streams = [indices]
    if second:
        # Create another live slot of the same generation by exchanging two index triplets.
        corners = list(range(108))
        corners[:3], corners[102:105] = corners[102:105], corners[:3]
        streams.append(struct.pack("<108I", *corners))
    directory, blocks = bytearray(), bytearray()
    for stream in streams:
        block = vertices + stream + ranges
        block += bytes(-len(block) % 16)
        base = 32 * len(streams) + len(blocks)
        directory.extend(struct.pack("<8I", 4, base, len(block), 1, 0, len(vertices), 0,
                                     len(vertices) + len(indices)))
        blocks.extend(block)
    return bytes(directory + blocks)


def grid_origins(storage, slot):
    """Validate all three corners before using fixed scanline widths, even for clipped sections."""
    _, base, _, _, positions, indices, _, _ = struct.unpack_from("<8I", storage, 32 * slot)
    origins = []
    exchanged = {0: 34, 34: 0} if slot else {}
    for triangle in range(36):
        corners = struct.unpack_from("<3I", storage, base + indices + triangle * 12)
        first = 3 * exchanged.get(triangle, triangle)
        check(corners == (first, first + 1, first + 2), "grid index triplet")
        points = []
        for vertex in corners:
            x, y, z = struct.unpack_from("<3f", storage, base + positions + vertex * 12)
            check(z == 0, "grid depth")
            points.append(((1 + x / 2) * SIZE / 2, (1 - y / 2) * SIZE / 2))
        left, top = points[0]
        check(left.is_integer() and top.is_integer() and
              points[1:] == [(left, top + 6), (left + 5, top)], "grid triangle shape")
        origins.append((int(left), int(top)))
    return origins


class MixedTrial:
    """CPU wire samples. Generate pixels by scanline, independent of mixed_reference."""

    def __init__(self, capacity=3, *, order=(0, 1, 2), passing=True, enabled=True, frame=FRAME,
                 swapped=False, override=False, palette=(RED, GREEN), shift_x=0, shear=0):
        self.frame = frame
        self.capacity = capacity
        self.passing = passing and enabled
        self.swapped = swapped
        self.override = override
        self.palette = palette
        self.shift_x = shift_x
        self.group_capacity = 5 if capacity and enabled else 0
        self.requested = 3 if self.passing else 0
        retained = min(capacity, self.requested)
        dropped = self.requested - retained
        items = [(0, i, 7, 4) for i in range(retained)]
        self.files = {"bucket.bin": rows([(self.requested, retained, dropped, int(dropped > 0))]),
                      "items.bin": rows(items) + bytes(16 * (capacity - retained))}
        image = bytearray(b"\xff" * SIZE * SIZE * 4)
        colors = bytearray(BLUE * SIZE * SIZE)
        if self.group_capacity:
            x = 0 if passing or shift_x else 7
            matrix = (1, 0, 0, 0, 0, 1, 0, 0, shear, 0, 1, 0, x, 0, 0, 1)
            self.files["instances.bin"] = struct.pack("<4I16f4I", 7, int(swapped), 4, 1,
                                                      *matrix, 2, 0, 0, 0)
            self.files["geometries.bin"] = struct.pack("<4I8f", 4, 108, 36, 3,
                                                        -1.5, -1.375, 0, 0, 1.3125, 1.5, 0, 0)
            if swapped:
                self.files["geometries.bin"] *= 2
            storage = grid_storage(second=swapped)
            self.files["geometryData.bin"] = storage
            origins = grid_origins(storage, int(swapped))
            mapping = (0, 0 if override else 1, 0)
            self.files["materialMaps.bin"] = bytes(32) + rows(
                (slot, (3, 9)[slot], 0, 0) for slot in mapping)
            self.files["materials.bin"] = b"".join(
                struct.pack("<I12x4f", generation, *(value / 255 for value in color))
                for generation, color in zip((3, 9), palette))
            # Independent known expansion. Only whole sections may move.
            blocks = (((0, 0, 1, 0),),
                      ((1, 0, 16, 0), (1, 16, 16, 0), (1, 32, 1, 0)),
                      ((2, 0, 2, 0),))
            records = [record for i in order if i < retained for record in blocks[i]]
            q = len(records)
            low, high = frame.publication & 0xffffffff, frame.publication >> 32
            self.files["groups.bin"] = rows(records) + bytes(16 * (self.group_capacity - q))
            self.files["header.bin"] = rows([(q, 0, low, high)])
            self.files["arguments.bin"] = struct.pack("<3I", q, 1, 1)
            markers = bytearray(SIZE * SIZE * 4)
            for g, group in enumerate(records):
                owner, offset, count, _ = group
                struct.pack_into("<12I", markers, g * SIZE * 4, g + 1, *group,
                                 *items[owner], q, low, high)
                for j in range(count):
                    triangle = (0, 1, 34)[owner] + offset + j
                    left, top = origins[triangle]
                    left += shift_x
                    rgba = palette[mapping[owner]][:3] + b"\xff"
                    for y, width in enumerate((5, 4, 3, 2, 1)):
                        width = min(left + width, SIZE) - max(left, 0)
                        if width <= 0:
                            continue
                        start = ((top + y) * SIZE + max(left, 0)) * 4
                        image[start:start + width * 4] = WORD.pack((g << 7) | j) * width
                        colors[start:start + width * 4] = rgba * width
            self.files["markers.rgba"] = bytes(markers)
        self.files["visibility.rgba"] = bytes(image)
        self.files["color.rgba"] = bytes(colors)
        self.sources = {name: Source(i, 1, 0, len(raw))
                        for i, (name, raw) in enumerate(self.files.items())}

    def verify(self, *, markers=False, changes=None, accent_key="green"):
        def read(name):
            return self.frame, self.sources[name], (changes or {}).get(name, self.files[name])

        instance, geometry = Handle(0, 7), Handle(int(self.swapped), 4)
        paints = (Handle(0, 3), Handle(1, 9))
        keys = CreationKeys({instance: "grid"}, {geometry: "G1" if self.swapped else "G0"},
                            dict(zip(paints, ("red", accent_key))))
        references = dynamic_reference(
            instance, geometry, paints, capacity=self.capacity, passing=self.passing,
            mapping_base=2, swapped=self.swapped, override=self.override, colors=self.palette,
            shift_x=self.shift_x)
        options = dict(capacity=self.capacity, requested=self.requested,
                       group_capacity=self.group_capacity, references=references, keys=keys,
                       material_colors=dict(zip(paints, self.palette)))
        if markers:
            return verify_group_markers(self.frame, self.sources, read, **options)
        return verify_visibility(self.frame, self.sources, read, extent=(SIZE, SIZE), **options)


class VisibilityTests(unittest.TestCase):
    def test_grid_corners(self):
        storage = grid_storage(second=True)
        _, base, _, _, positions, indices, _, _ = struct.unpack_from("<8I", storage, 32)
        partial = bytearray(storage)
        struct.pack_into("<3I", partial, base + indices, 102, 1, 2)
        struct.pack_into("<3I", partial, base + indices + 34 * 12, 0, 103, 104)
        with self.assertRaisesRegex(ValueError, "grid index triplet"):
            grid_origins(partial, 1)
        distorted = bytearray(storage)
        struct.pack_into("<f", distorted, base + positions + 104 * 12, 0)
        with self.assertRaisesRegex(ValueError, "grid triangle shape"):
            grid_origins(distorted, 1)
        restored = grid_origins(storage, 1)
        self.assertEqual((restored[0], restored[34]), ((40, 48), (8, 8)))

    def test_dynamic_rebinding(self):
        base = MixedTrial()
        swapped = MixedTrial(swapped=True)
        original, changed = base.verify(), swapped.verify()
        self.assertEqual(base.files["color.rgba"], swapped.files["color.rgba"])
        self.assertEqual(sum(original[p][2:] != h[2:] for p, h in changed.items() if h), 30)
        for xy, before, after in (((8, 8), 0, 34), ((40, 48), 34, 0)):
            self.assertEqual(original[xy][3], before)
            self.assertEqual(changed[xy][3], after)
        with self.assertRaisesRegex(ValueError, "cross-Run identity"):
            compare_runs(original, changed)
        with self.assertRaisesRegex(ValueError, "cross-Run group membership"):
            compare_group_members(base.verify(markers=True), swapped.verify(markers=True))
        # Holding the old slot is wrong even if both generations and all colors agree.
        for name, reason in (("instances.bin", "scene binding"), ("visibility.rgba", "identity")):
            with self.assertRaisesRegex(ValueError, reason):
                swapped.verify(changes={name: base.files[name]})
        # The retained standard triangle 0 now occupies the bottom row. Standard
        # triangle 34 has not been retained and cannot reveal the old top-left cell.
        clipped = MixedTrial(2, swapped=True).verify()
        self.assertIsNone(clipped[8, 8])
        self.assertEqual(clipped[40, 48][3], 0)
        compare_runs(changed, MixedTrial(swapped=True, order=(2, 1, 0)).verify())
        compare_runs(original, base.verify())

    def test_dynamic_materials(self):
        cyan = bytes((0, 255, 255, 255))
        base = MixedTrial(swapped=True)
        override = MixedTrial(swapped=True, override=True)
        edit = MixedTrial(swapped=True, palette=(RED, cyan))
        before = base.verify()
        self.assertEqual(before[32, 48][-1], "green")
        self.assertEqual(override.verify()[32, 48][-1], "red")
        self.assertEqual(base.files["materials.bin"], override.files["materials.bin"])
        self.assertEqual(base.files["materialMaps.bin"], edit.files["materialMaps.bin"])
        pixels = struct.iter_unpack("<4s", edit.files["color.rgba"])
        self.assertEqual(sum(rgba == cyan for rgba, in pixels), 495)
        for trial, name, reason in ((override, "materialMaps.bin", "scene binding"),
                                    (edit, "materials.bin", "material base color"),
                                    (edit, "color.rgba", "color")):
            with self.assertRaisesRegex(ValueError, reason):
                trial.verify(changes={name: base.files[name]})
        # A same-slot color edit changes the image but preserves the surface identities.
        compare_runs(before, edit.verify())
        compare_runs(before, base.verify())
        # Content versions from the edit log remain distinct even after RGB recovery.
        initial = base.verify(accent_key=("accent", 1))
        for trial, revision in ((edit, 2), (base, 3)):
            with self.assertRaisesRegex(ValueError, "cross-Run identity"):
                compare_runs(initial, trial.verify(accent_key=("accent", revision)))

    def test_dynamic_view(self):
        # The grid lies at z=0. View translation is applied before projection with w=2.
        base = MixedTrial()
        shift = int(0.25 * SIZE / 4)
        moved = MixedTrial(shift_x=shift)
        hits = moved.verify()
        self.assertIsNone(hits[8, 8])
        self.assertEqual(hits[12, 8], base.verify()[8, 8])
        self.assertEqual(hits[36, 48][3], 33)
        for stale in (base, MixedTrial(shift_x=-shift)):
            with self.assertRaisesRegex(ValueError, "identity"):
                moved.verify(changes={"visibility.rgba": stale.files["visibility.rgba"]})
        # Negative X crops the left edge instead of wrapping into the previous row.
        cropped = MixedTrial(shift_x=-10).verify()
        self.assertEqual(cropped[0, 8][3], 0)
        self.assertIsNone(cropped[63, 7])
        compare_runs(base.verify(), MixedTrial(order=(1, 2, 0)).verify())

    def test_dynamic_fallback(self):
        # For this affine shear the inverse uses the opposite coefficient. All grid
        # vertices have z=0, so it cannot change any mathematical plane distance.
        shear = fp32(2.0 ** -100)
        self.assertTrue(0 < shear < 2.0 ** -96)
        for view_x, right in ((0, 3.5), (0.25, 3.25), (8, -4.5)):
            maxima = tuple(map(max, zip(*(
                (2 + x + view_x, 2 - y, 2 - x - view_x, 2 + y, 2 - 0.1)
                for x in (-1.5, 1.3125) for y in (-1.375, 1.5)))))
            self.assertEqual(maxima, (3.3125 + view_x, 3.375, right, 3.5, 1.9))
        shift = 8 * SIZE // 4
        culled = MixedTrial(shift_x=shift, passing=False)
        fallback = MixedTrial(shift_x=shift, shear=shear)
        self.assertEqual(FLOAT.unpack_from(fallback.files["instances.bin"], 16 + 8 * 4)[0], shear)
        self.assertEqual(fallback.files["color.rgba"], BLUE * SIZE ** 2)
        compare_runs(culled.verify(), fallback.verify())
        self.assertEqual(culled.verify(markers=True), ())
        members = fallback.verify(markers=True)
        self.assertEqual(len(members), 5)
        with self.assertRaisesRegex(ValueError, "bucket"):
            fallback.verify(changes={"bucket.bin": culled.files["bucket.bin"]})
        compare_group_members(members, fallback.verify(markers=True))

    def test_mixed_sequence(self):
        original = MixedTrial().verify()
        for i, (capacity, q, triangles) in enumerate(((3, 5, 36), (2, 4, 34), (1, 1, 1),
                                                      (0, 0, 0), (3, 5, 36))):
            frame = FRAME._replace(publication=FRAME.publication + i, execution=15 + i,
                                   submission=(1, 37 + i))
            trial = MixedTrial(capacity, frame=frame)
            hits = trial.verify()
            self.assertEqual(len(hits), SIZE * SIZE)
            self.assertEqual(sum(h is not None for h in hits.values()), triangles * 15)
            if capacity:
                self.assertEqual(len(trial.files["groups.bin"]), 80)
                members = trial.verify(markers=True)
                self.assertEqual(len(members), q)
                self.assertEqual(sum(group[4] for group in members), triangles)
            else:
                self.assertNotIn("arguments.bin", trial.files)
                self.assertNotIn("markers.rgba", trial.files)
            if capacity >= 2:
                self.assertEqual(hits[32, 48][2:], (1, 33, "green"))
            if capacity == 3:
                compare_runs(original, hits)
                self.assertEqual(hits[40, 48][2:], (2, 34, "red"))
            else:
                self.assertIsNone(hits[40, 48])
        culled = MixedTrial(passing=False)
        self.assertEqual(culled.verify(markers=True), ())
        self.assertEqual(set(culled.verify().values()), {None})
        disabled = MixedTrial(enabled=False)
        self.assertNotIn("arguments.bin", disabled.files)
        self.assertNotIn("markers.rgba", disabled.files)
        compare_runs(culled.verify(), disabled.verify())

    def test_mixed_order(self):
        full = MixedTrial()
        expected = full.verify()
        groups = full.verify(markers=True)
        self.assertEqual([g[3:5] for g in groups], [(0, 1), (1, 16), (17, 16), (33, 1), (34, 2)])
        for order in itertools.permutations(range(3)):
            trial = MixedTrial(order=order)
            compare_runs(expected, trial.verify())
            compare_group_members(groups, trial.verify(markers=True))
        reordered = MixedTrial(order=(2, 1, 0))
        for markers, name, reason in ((True, "markers.rgba", "marker row"),
                                      (False, "visibility.rgba", "identity")):
            with self.assertRaisesRegex(ValueError, reason):
                reordered.verify(markers=markers, changes={name: full.files[name]})
        compare_runs(expected, reordered.verify())
        compare_group_members(groups, reordered.verify(markers=True))

    def test_mixed_tail(self):
        trial = MixedTrial()
        original = trial.verify()
        markers = trial.verify(markers=True)
        key = "visibility.rgba"
        offset = (48 * SIZE + 32) * WORD.size
        # j=1 after triangle 33 would alias a real triangle in the next section.
        self.assertEqual(WORD.unpack_from(trial.files[key], offset)[0], 3 << LOCAL_BITS)
        for code, reason in (((3 << LOCAL_BITS) | 1, "triangle outside group"),
                             (4 << LOCAL_BITS, "identity"), (5 << LOCAL_BITS, "group outside")):
            with self.assertRaisesRegex(ValueError, reason):
                trial.verify(changes={key: replace_word(trial.files[key], offset, code)})
        # Swap groups within a section, interleave a short section, overrun the last
        # group, or stop its expansion early. Neither reader may accept these tables.
        raw = trial.files["groups.bin"]
        groups = [raw[i:i + 16] for i in range(0, len(raw), 16)]
        for changes in (
                {"groups.bin": b"".join(groups[i] for i in (0, 2, 1, 3, 4))},
                {"groups.bin": b"".join(groups[i] for i in (0, 1, 4, 2, 3))},
                {"groups.bin": replace_word(raw, 3 * 16 + 8, 2)},
                {"header.bin": replace_word(trial.files["header.bin"], 0, 3)}):
            for marked in (False, True):
                with self.assertRaisesRegex(ValueError, "group [123]|short expansion"):
                    trial.verify(markers=marked, changes=changes)
        compare_runs(original, trial.verify())
        compare_group_members(markers, trial.verify(markers=True))

    def test_mixed_partition(self):
        # Even C=1 must reject invalid sections outside the retained working prefix.
        trial = MixedTrial(1)
        key = "geometryData.bin"
        data = trial.files[key]
        # One directory record, 108 float3 vertices and 108 uint32 indices.
        ranges = 32 + 108 * (12 + 4)
        for section, start, count in ((0, 1, 1), (1, 0, 33), (1, 2, 32),
                                      (1, 1, 0), (2, 34, 1), (2, 34, 3)):
            wrong = bytearray(data)
            struct.pack_into("<2I", wrong, ranges + section * 8, start, count)
            with self.assertRaisesRegex(ValueError, "triangle range|section coverage"):
                trial.verify(changes={key: bytes(wrong)})
        self.assertEqual(len(trial.verify(markers=True)), 1)
        self.assertEqual(trial.verify()[8, 8][2:], (0, 0, "red"))

    def test_group_markers(self):
        full = marker_trial()
        members = full.verify()
        self.assertEqual(len(members), FACES_PER_CUBE)
        self.assertEqual(members[0], ((0, 2, 0), "unit cube, six sections", 0, 0, 2,
                                      "default red"))
        self.assertEqual(members[1][-1], "override green")
        # No normal pixel reveals retained B0, even though it must mark its own row.
        visible = Trial((1,), CAPACITY).verify()
        self.assertFalse(any(h and h[2] == 0 for h in visible.values()))
        self.assertEqual(marker_trial(capacity=CUT_SECTIONS).verify(), members[:CUT_SECTIONS])
        self.assertEqual(marker_trial(reverse=True).verify(), members[::-1])
        self.assertEqual(marker_trial(()).verify(), ())
        self.assertEqual(full.verify(), members)

    def test_marker_reordering(self):
        # Verify raw order in each Run first. Group and work numbers are not portable.
        first = marker_trial((0, 1))
        other = marker_trial((1, 0), scene=REUSED, reverse=True,
                             frame=FRAME._replace(run="other", publication=1 << 32))
        expected = first.verify(keys=version_keys(FIRST))
        keys = version_keys(REUSED)
        actual = other.verify(keys=keys)
        self.assertNotEqual(expected, actual)
        compare_group_members(expected, actual)
        for wrong in (version_keys(REUSED, 2, 1), version_keys(REUSED, 1, 2)):
            with self.assertRaisesRegex(ValueError, "cross-Run group membership"):
                compare_group_members(expected, other.verify(keys=wrong))
        # Two legal reservations of 6+2 need not have the same membership.
        left = marker_trial((0, 1), 8).verify()
        right = marker_trial((1, 0), 8).verify()
        with self.assertRaisesRegex(ValueError, "cross-Run group membership"):
            compare_group_members(left, right)
        compare_group_members(expected, other.verify(keys=keys))

    def test_split_group_markers(self):
        # The first section owns [0,3). The next spans two groups and starts at 3.
        trial = marker_trial(capacity=2)
        first, count = 3, 17
        prefix = (FIRST.binding(1, 0)._replace(count=first),
                  FIRST.binding(1, 1)._replace(first=first, count=count))
        trial.options.update(requested=2, group_capacity=3, references={prefix: ()})
        positions = struct.pack("<9f", 0, 0, 0, 1, 0, 0, 0, 1, 0)
        indices = struct.pack("<3I", 0, 1, 2) * (first + count)
        block = positions + indices + struct.pack("<4I", 0, first, first, count)
        block += bytes(-len(block) % 16)
        directory = struct.pack("<8I", 1, 32, len(block), 1, 0, len(positions), 0,
                                len(positions) + len(indices))
        image = bytearray(SIZE * SIZE * 4)
        groups = [(0, 0, 3, 0), (1, 0, 16, 0), (1, 16, 1, 0)]
        for g, group in enumerate(groups):
            struct.pack_into("<12I", image, g * SIZE * 4, g + 1, *group,
                             1, group[0], 1, 1, 3, FRAME.publication, 0)
        for name, raw in (
                ("bucket.bin", rows([(2, 2, 0, 0)])),
                ("instances.bin", replace_word(trial.files["instances.bin"], 12, 0)),
                ("geometries.bin", struct.pack("<4I8f", 1, 3, first + count, 2,
                                               0, 0, 0, 0, 1, 1, 0, 0)),
                ("geometryData.bin", directory + block),
                ("groups.bin", rows(groups)),
                ("header.bin", rows([(3, 0, FRAME.publication, 0)])),
                ("arguments.bin", struct.pack("<3I", 3, 1, 1)),
                ("markers.rgba", bytes(image))):
            trial.files[name] = raw
            trial.sources[name] = trial.sources[name]._replace(size=len(raw))
        original = trial.verify()
        self.assertEqual([member[3:5] for member in original], [(0, 3), (3, 16), (19, 1)])
        with self.assertRaisesRegex(ValueError, "marker row 2 column 2"):
            trial.verify(changes={"markers.rgba": replace_word(image, 2 * SIZE * 4 + 8, 19)})
        ranges = len(directory) + len(positions) + len(indices)
        with self.assertRaisesRegex(ValueError, "triangle range"):
            trial.verify(changes={"geometryData.bin": replace_word(directory + block, ranges, 3)})
        self.assertEqual(trial.verify(), original)

    def test_marker_rows(self):
        trial = marker_trial()
        original = trial.verify()
        image = trial.files["markers.rgba"]
        stride = SIZE * WORD.size
        # B0 and B5 are both red. Neither copying the row nor preserving only its ID works.
        b5 = image[5 * stride:6 * stride]
        for row in (bytes(stride), b5, image[:4] + b5[4:]):
            with self.assertRaisesRegex(ValueError, "marker row 0"):
                trial.verify(changes={"markers.rgba": row + image[stride:]})
        for column in range(12):
            offset = WORD.size * column
            value, = WORD.unpack_from(image, offset)
            with self.subTest(column=column), self.assertRaisesRegex(
                    ValueError, f"marker row 0 column {column}"):
                trial.verify(changes={"markers.rgba": replace_word(image, offset, value ^ 1)})
        for offset, message in ((12 * WORD.size, "padding"), (stride - 4, "padding"),
                                (6 * stride, "tail"), (len(image) - 4, "tail")):
            with self.assertRaisesRegex(ValueError, message):
                trial.verify(changes={"markers.rgba": replace_word(image, offset, 1)})
        for case in (marker_trial(()), marker_trial(capacity=2)):
            with self.assertRaisesRegex(ValueError, "marker"):
                case.verify(changes={"markers.rgba": image})
        self.assertEqual(trial.verify(), original)

    def test_marker_sources(self):
        trial = marker_trial()
        original = trial.verify()
        for name in trial.files:
            source = trial.sources[name]
            wrong = {**trial.sources, name: source._replace(version=source.version + 1)}
            with self.subTest(name=name), self.assertRaisesRegex(ValueError, "source"):
                trial.verify(sources=wrong)
        for name in ("markers.rgba", "arguments.bin"):
            raw = trial.files.pop(name)
            with self.assertRaisesRegex(ValueError, "missing observation"):
                trial.verify()
            trial.files[name] = raw
            with self.assertRaisesRegex(ValueError, "range"):
                trial.verify(changes={name: raw[:-4]})

            def previous(key):
                frame = FRAME._replace(execution=14) if key == name else FRAME
                return frame, trial.sources[key], trial.files[key]

            with self.assertRaisesRegex(ValueError, f"{name} frame"):
                verify_group_markers(FRAME, trial.sources, previous, **trial.options)
        for name, offset, value, message in (
                ("arguments.bin", 0, 5, "arguments"), ("arguments.bin", 4, 2, "arguments"),
                ("arguments.bin", 8, 0, "arguments"), ("header.bin", 4, 1, "header flags"),
                ("bucket.bin", 0, 5, "bucket"), ("groups.bin", 16, 0, "group owner"),
                ("items.bin", 4, 5, "scene binding"), ("materials.bin", 16, 0, "base color")):
            with self.subTest(name=name, offset=offset), self.assertRaisesRegex(ValueError, message):
                trial.verify(changes={name: replace_word(trial.files[name], offset, value)})
        for limit in (0, SIZE + 1):
            with self.assertRaisesRegex(ValueError, "marker capacity"):
                trial.verify(group_capacity=limit)
        with self.assertRaisesRegex(ValueError, "material plan"):
            trial.verify(material_colors=None)
        self.assertEqual(trial.verify(), original)

    def test_channels(self):
        write = source("MeshVisibility.slang")
        read = source("ResolveVisibility.slang")
        self.assertIn("nointerpolationuintcode:", write)
        self.assertIn("(groupIndex<<SceneAbi::kVisibilityTriangleBits)|local", write)
        self.assertIn("uint4(round(image.Load(int3(int2(position.xy),0))*255.0))", read)
        check_channels(write, read)
        with self.assertRaisesRegex(ValueError, "on write"):
            check_channels(write.replace("code>>8", "code>>16"), read)
        with self.assertRaisesRegex(ValueError, "on read"):
            check_channels(write, read.replace("bytes.w<<24", "bytes.w<<16"))

    def test_identity_and_tail(self):
        binding = FIRST.binding(0, 0)._replace(first=10, count=17)
        tail = ((0, 0, 16, 0), (0, 16, 1, 0))
        groups = validate_groups(tail, (binding,), 2)
        self.assertEqual(decode(0, groups, (binding,)), Hit(binding, 10))
        self.assertEqual(decode(15, groups, (binding,)), Hit(binding, 25))
        self.assertEqual(decode(128, groups, (binding,)), Hit(binding, 26))
        self.assertIsNone(decode(BACKGROUND, (), ()))
        for code in (TRIANGLES_PER_GROUP, 127, 129, 256, BACKGROUND - 1):
            with self.assertRaises(ValueError):
                decode(code, groups, (binding,))
        for bad in ((1, 0, 16, 0), (0, 1, 16, 0), (0, 0, 15, 0), (0, 0, 16, 1)):
            with self.assertRaises(ValueError):
                validate_groups((bad, tail[1]), (binding,), 2)

    def test_same_triangle_wrong_instance(self):
        trial = Trial()
        offset = (32 * SIZE + 45) * 4
        vb = trial.files["visibility.rgba"]
        self.assertEqual(vb[offset:offset + 4], bytes((129, 3, 0, 0)))
        actual = trial.verify()
        self.assertEqual(actual[45, 32], ((0, 2, 0), "unit cube, six sections",
                                         1, 3, "override green"))
        # A1 and B1 both contain standard triangle 3. Keep the correct green pixel unchanged.
        with self.assertRaisesRegex(ValueError, r"identity \(45, 32\).*0x81"):
            trial.verify(changes={"visibility.rgba": replace_word(vb, offset, 0x081)})
        self.assertEqual(actual, trial.verify())

    def test_reordered_work_and_runs(self):
        a_first = Trial()
        b_first = Trial((1, 0))
        reordered = Trial(reverse=True)
        pixel = 4 * (32 * SIZE + 45)
        for trial, code in ((a_first, 0x381), (reordered, 1), (b_first, 0x081)):
            self.assertEqual(WORD.unpack_from(trial.files["visibility.rgba"], pixel)[0], code)
            self.assertEqual(trial.verify()[45, 32], a_first.verify()[45, 32])
        self.assertEqual(a_first.verify(), reordered.verify())
        with self.assertRaisesRegex(ValueError, "identity"):
            a_first.verify(changes={"groups.bin": reordered.files["groups.bin"]})
        with self.assertRaisesRegex(ValueError, "reservation"):
            a_first.verify(changes={"items.bin": a_first.files["items.bin"][16:32] +
                                    a_first.files["items.bin"][0:16] +
                                    a_first.files["items.bin"][32:]})
        # Different raw handles, mapping allocations, block order and group indices.
        reference_image = Trial(capacity=CAPACITY).verify()
        second = Trial((1, 0), CAPACITY, reverse=True, scene=REUSED,
                       frame=FRAME._replace(run="second", scene=3))
        compare_runs(reference_image, second.verify())
        keys = REUSED.keys()
        births = tuple(keys.instances.values())
        wrong = dict(zip(REUSED.instances, reversed(births)))
        for broken in (keys._replace(instances=wrong),
                       keys._replace(geometries={REUSED.cube: "different cube"}),
                       keys._replace(materials=dict(zip(REUSED.paints, ("other red", "green"))))):
            with self.assertRaisesRegex(ValueError, "cross-Run identity"):
                compare_runs(reference_image, second.verify(keys=broken))
        with self.assertRaisesRegex(ValueError, "ambiguous creation"):
            second.verify(keys=keys._replace(instances=dict.fromkeys(REUSED.instances, births[0])))
        compare_runs(reference_image, second.verify())

    def test_wrong_binding_and_recovery(self):
        trial = Trial()
        original = trial.verify()
        # Each edit replaces one observed word and leaves both images untouched.
        for name, byte, value, field in (
                ("instances", 96 + 4, 1, "scene binding"),    # identical, same-generation cube
                ("instances", 96 + 80, 0, "scene binding"),   # valid but wrong map interval
                ("instances", 96, 2, "instance generation"),
                ("instances", 96 + 12, 0, "flags"),
                ("items", 16 * 7 + 12, 2, "geometry generation"),
                ("geometryData", 0, 2, "directory generation"),
                ("geometryData", 4, 0, "geometry block"),
                ("geometryData", 64 + 24 * 12, 24, "vertex"),
                ("geometries", 0, 2, "geometry generation"),
                ("materialMaps", 7 * 16, 0, "scene binding"),
                ("materialMaps", 7 * 16 + 4, 2, "material generation"),
                ("materials", 32, 2, "material generation"),
                ("header", 12, 1, "header publication"),
                ("header", 4, 1, "header flags"),
                ("groups", 8 * 16, 1, "group tail"),
                ("groups", 0, 1, "group owner")):
            with self.subTest(name=name, byte=byte):
                key = name + ".bin"
                bad = replace_word(trial.files[key], byte, value)
                with self.assertRaisesRegex(ValueError, field):
                    trial.verify(changes={key: bad})
                self.assertEqual(original, trial.verify())

        # A legal old reservation from a different view has the same length and generations.
        right = Trial((1,), CAPACITY)
        left = Trial((0,), CAPACITY)
        with self.assertRaisesRegex(ValueError, "reservation.*item 0"):
            right.verify(changes={"items.bin": left.files["items.bin"]})
        right.verify()

    def test_same_color_different_material(self):
        trial = Trial()
        # Add a live third material identical to red, including its generation.
        materials = trial.files["materials.bin"]
        trial.files["materials.bin"] = materials + materials[:32]
        trial.sources["materials.bin"] = trial.sources["materials.bin"]._replace(size=3 * 32)
        original = trial.verify()
        key = "materialMaps.bin"
        substitute = replace_word(trial.files[key], 6 * 16, 2)
        with self.assertRaisesRegex(ValueError, "scene binding at item 6"):
            trial.verify(changes={key: substitute})
        self.assertEqual(original, trial.verify())

    def test_material_edit_and_recovery(self):
        # A non-primary color also exercises exact FP32 conversion and forced opaque output.
        tint = bytes((19, 127, 241, 37))
        before = Trial()
        edit = Trial(frame=FRAME._replace(revision=3, publication=FRAME.publication + 1,
                                          execution=16, submission=(1, 38)),
                     palette=(RED, tint))
        restored = Trial(frame=FRAME._replace(revision=4, publication=FRAME.publication + 2,
                                              execution=17, submission=(1, 39)))
        for name in ("materialMaps.bin", "items.bin", "groups.bin", "visibility.rgba"):
            self.assertEqual(before.files[name], edit.files[name])
        location = (SIZE * 32 + 45) * 4
        self.assertEqual(edit.files["color.rgba"][location:location + 4], tint[:3] + b"\xff")
        self.assertNotEqual(edit.files["color.rgba"], before.files["color.rgba"])
        original = before.verify()
        self.assertEqual(original, edit.verify())  # Physical surface identities survived the edit.
        key = "materials.bin"
        with self.assertRaisesRegex(ValueError, "material base color"):
            edit.verify(changes={key: before.files[key]})
        with self.assertRaisesRegex(ValueError, "material base color"):
            restored.verify(changes={key: edit.files[key]})
        stale = {"color.rgba": before.files["color.rgba"]}
        with self.assertRaisesRegex(ValueError, "color"):
            edit.verify(changes=stale)
        with self.assertRaisesRegex(ValueError, "material pixel"):
            edit.verify(changes=stale, references=before.options["references"])
        # An earlier, valid ticket must fail even when restored color bytes are identical.
        def mixed(name):
            trial = before if name == key else restored
            return trial.frame, trial.sources[name], trial.files[name]

        with self.assertRaisesRegex(ValueError, "materials.bin frame"):
            verify_visibility(restored.frame, restored.sources, mixed, **restored.options)
        self.assertEqual(original, edit.verify())
        self.assertEqual(original, restored.verify())
        self.assertEqual(before.files["color.rgba"], restored.files["color.rgba"])

    def test_material_not_visible(self):
        # A passing B0 alone does not use the green B1 override. Whole-view culling
        # still binds the tables, too. Neither case can attest to green from pixels.
        for trial in (Trial((1,), 1), Trial((), CAPACITY)):
            identity = trial.verify()
            self.assertFalse(any(hit and hit[-1] == "override green" for hit in identity.values()))
            key = "materials.bin"
            table = trial.files[key]
            green_offset = 32 + 16
            for index in range(4):
                offset = green_offset + index * WORD.size
                bits, = WORD.unpack_from(table, offset)
                bad = replace_word(table, offset, bits ^ 1)
                with self.assertRaisesRegex(ValueError, "material base color"):
                    trial.verify(changes={key: bad})
            with self.assertRaisesRegex(ValueError, "material plan"):
                trial.verify(material_colors={FIRST.paints[0]: RED})
            self.assertEqual(identity, trial.verify())

    def test_occluded_material_edit(self):
        # B0 is retained but lies entirely behind B5. Give it a third live material
        # while leaving all visible surfaces and every pixel unchanged.
        trial = Trial((1,), CAPACITY)
        original = trial.verify()
        self.assertEqual(intersections(38, 32), [11, 0])
        self.assertFalse(any(hit and hit[2] == 0 for hit in original.values()))
        hidden = Handle(2, 1)
        key = "materials.bin"
        table = trial.files[key]
        trial.files[key] = table + struct.pack("<4I4f", 1, 0, 0, 0, 1, 1, 0, 1)
        trial.sources[key] = trial.sources[key]._replace(size=3 * 32)
        trial.files["materialMaps.bin"] = replace_word(trial.files["materialMaps.bin"],
                                                      6 * 16, hidden.slot)
        (prefix, pixels), = trial.options["references"].items()
        prefix = (prefix[0]._replace(material=hidden), *prefix[1:])
        keys = trial.options["keys"]
        trial.options.update(references={prefix: pixels},
                             keys=keys._replace(materials={**keys.materials, hidden: "yellow"}))
        trial.options["material_colors"][hidden] = bytes((255, 255, 0, 255))
        self.assertEqual(original, trial.verify())
        # Substitute a valid, same-generation red row. Neither image can reveal this fault.
        with self.assertRaisesRegex(ValueError, "material base color"):
            trial.verify(changes={key: table + table[:32]})
        self.assertEqual(original, trial.verify())

    def test_no_candidates_with_storage(self):
        trial = Trial((), CAPACITY, enabled=False)
        self.assertEqual(set(trial.files),
                         {"items.bin", "bucket.bin", "visibility.rgba", "color.rgba"})
        self.assertEqual(trial.files["items.bin"], bytes(CAPACITY * 16))
        self.assertEqual(trial.files["color.rgba"], BLUE * SIZE ** 2)
        self.assertEqual(trial.files["visibility.rgba"], b"\xff" * (4 * SIZE ** 2))
        self.assertEqual(set(trial.verify().values()), {None})
        with self.assertRaisesRegex(ValueError, "item tail"):
            trial.verify(changes={"items.bin": Trial(capacity=CAPACITY).files["items.bin"]})
        with self.assertRaisesRegex(ValueError, "group outside"):
            trial.verify(changes={"visibility.rgba": bytes(4 * SIZE ** 2)})
        with self.assertRaisesRegex(ValueError, "color"):
            trial.verify(changes={"color.rgba": RED * SIZE ** 2})
        self.assertEqual(set(trial.verify().values()), {None})

    def test_frame_and_sources(self):
        trial = Trial()
        for name, value in zip(Frame._fields, ("other", 2, 1, 3, 2, 16, (1, 38))):
            with self.subTest(field=name), self.assertRaisesRegex(ValueError, "frame"):
                trial.verify(observed=FRAME._replace(**{name: value}))
        for name, source in trial.sources.items():
            with self.subTest(name=name):
                for field in Source._fields:
                    wrong = source._replace(**{field: getattr(source, field) + 1})
                    with self.assertRaisesRegex(ValueError, "source"):
                        trial.verify(sources={**trial.sources, name: wrong})
                with self.assertRaisesRegex(ValueError, "range"):
                    trial.verify(changes={name: trial.files[name][:-1]})
        missing = trial.files.pop("instances.bin")
        with self.assertRaisesRegex(ValueError, "missing observation instances.bin"):
            trial.verify()
        trial.files["instances.bin"] = missing
        trial.verify()

    def test_same_color_does_not_identify_a_triangle(self):
        self.assertEqual(intersections(38, 32), [11, 0])
        right = (1,)
        full = Trial(right, CAPACITY)
        cut = Trial(right, CUT_SECTIONS, frame=FRAME._replace(
            publication=FRAME.publication + 1, execution=16, submission=(1, 38)))
        restored = Trial(right, CAPACITY, reverse=True, frame=FRAME._replace(
            publication=FRAME.publication + 2, execution=17, submission=(1, 39)))
        initial = full.verify()
        clipped = cut.verify()
        self.assertEqual(initial[38, 32][2:4], (5, 11))
        self.assertEqual(clipped[38, 32][2:4], (0, 0))
        self.assertIsNone(clipped[40, 32])
        self.assertEqual(initial[45, 32], clipped[45, 32])
        offset = (32 * SIZE + 38) * 4
        vb = full.files["visibility.rgba"]
        self.assertEqual(WORD.unpack_from(vb, offset)[0], (5 << LOCAL_BITS) | 1)
        with self.assertRaisesRegex(ValueError, r"identity \(38, 32\)"):
            full.verify(changes={"visibility.rgba": replace_word(vb, offset, 0)})
        with self.assertRaisesRegex(ValueError, "group outside"):
            cut.verify(changes={"visibility.rgba": vb})
        with self.assertRaisesRegex(ValueError, r"color \(40, 32\)"):
            pixel = (32 * SIZE + 40) * 4
            raw = cut.files["color.rgba"]
            cut.verify(changes={"color.rgba": raw[:pixel] + RED + raw[pixel + 4:]})
        self.assertEqual(clipped, cut.verify())
        self.assertEqual(initial, restored.verify())
        for empty in (Trial(capacity=0), Trial((), CAPACITY)):
            self.assertEqual(set(empty.verify().values()), {None})

    def test_right_sequence(self):
        camera = RIGHT_CAMERA.pack(*WORLD_TO_CLIP)
        steps = []
        for i, limit in enumerate((12, 2, 12)):
            frame = FRAME._replace(publication=FRAME.publication + i, execution=15 + i,
                                   submission=(1, 37 + i * 2))
            case = Trial((1,), limit, frame=frame, reverse=i == 2)
            steps.append((frame, (32, 1), camera, limit, case.verify(), case.files["color.rgba"]))
        verify_right_sequence(steps)
        full, cut, restored = steps
        frame, session, _, capacity, hits, color = cut
        for field, value in (("run", "restarted"), ("scene", 2), ("revision", 3), ("view", 2),
                             ("submission", (2, 39)), ("submission", (1, 37)),
                             ("publication", FRAME.publication), ("execution", FRAME.execution)):
            with self.subTest(field=field), self.assertRaisesRegex(ValueError, "right"):
                wrong = frame._replace(**{field: value})
                verify_right_sequence((full, (wrong, *cut[1:]), restored))
        with self.assertRaisesRegex(ValueError, "scope"):
            verify_right_sequence((full, cut, (restored[0], (33, 1), *restored[2:])))
        with self.assertRaisesRegex(ValueError, "camera"):
            verify_right_sequence((full, (frame, session, bytes(len(camera)), *cut[3:]), restored))
        with self.assertRaisesRegex(ValueError, "capacity"):
            verify_right_sequence((full, (*cut[:3], 6, hits, color), restored))
        with self.assertRaisesRegex(ValueError, "sequence length"):
            verify_right_sequence(steps[:2])
        with self.assertRaisesRegex(ValueError, "observation"):
            verify_right_sequence((full, (*cut[:4], None, color), restored))

        # A red foreground and the revealed red back surface are distinguishable only in hits.
        wrong = hits.copy()
        wrong[38, 32] = full[4][38, 32]
        with self.assertRaisesRegex(ValueError, r"identity \(38, 32\)"):
            verify_right_sequence((full, (*cut[:4], wrong, color), restored))
        # Removing the same stable pixel in every frame can fool a relative mask comparison.
        hidden = [(*s[:4], {xy: h for xy, h in s[4].items() if xy != (38, 32)}, s[5])
                  for s in steps]
        with self.assertRaisesRegex(ValueError, "stable pixel mask"):
            verify_right_sequence(hidden)
        verify_right_sequence(steps)

        # Separate, color-only samples. No hit data may be borrowed from the observed run.
        off = [(s[0]._replace(run="off", execution=0), session, camera, s[3], None, s[5])
               for s in steps]
        verify_right_sequence(off)
        with self.assertRaisesRegex(ValueError, r"color \(40, 32\)"):
            verify_right_sequence((off[0], (*off[1][:5], off[0][5]), off[2]))
        # Check the entire fixed mask, not only the probes.
        damaged = replace_word(color, 0, 0)
        with self.assertRaisesRegex(ValueError, r"color \(0, 0\)"):
            verify_right_sequence((off[0], (*off[1][:5], damaged), off[2]))
        verify_right_sequence(off)

    def test_versioned_alignment(self):
        # Align immutable versions from the edit log. Matching RGB is not a version key.
        first = Trial(capacity=CAPACITY)
        other = Trial((1, 0), CAPACITY, scene=REUSED, reverse=True,
                      frame=FRAME._replace(run="other", scene=2, revision=5))
        expected = first.verify(keys=version_keys(FIRST))
        aligned_keys = version_keys(REUSED)
        actual = other.verify(keys=aligned_keys)
        compare_runs(expected, actual)
        for wrong in (version_keys(REUSED, 2, 1), version_keys(REUSED, 1, 2)):
            with self.assertRaisesRegex(ValueError, "cross-Run identity"):
                compare_runs(expected, other.verify(keys=wrong))
        with self.assertRaisesRegex(ValueError, "stable pixel mask"):
            compare_runs(expected, {xy: h for xy, h in actual.items() if xy != (45, 32)})
        compare_runs(expected, other.verify(keys=aligned_keys))

    def test_versioned_right_sequence(self):
        camera = RIGHT_CAMERA.pack(*WORLD_TO_CLIP)
        keys = version_keys(REUSED)
        steps = []
        for i, limit in enumerate((CAPACITY, CUT_SECTIONS, CAPACITY)):
            frame = FRAME._replace(publication=FRAME.publication + i, execution=15 + i,
                                   submission=(1, 37 + i * 2))
            case = Trial((1,), limit, scene=REUSED, frame=frame, reverse=i == 2)
            steps.append((frame, (32, 1), camera, limit, case.verify(keys=keys),
                          case.files["color.rgba"]))
        verify_right_sequence(steps, scene=REUSED, keys=keys)
        with self.assertRaisesRegex(ValueError, "right creation key"):
            verify_right_sequence(steps, scene=REUSED, keys=version_keys(FIRST))
        for wrong in (version_keys(REUSED, 2, 1), version_keys(REUSED, 1, 2)):
            # A different geometry or material version can have identical pixels.
            changed = (*steps[2][:4], case.verify(keys=wrong), steps[2][5])
            with self.assertRaisesRegex(ValueError, "right identity"):
                verify_right_sequence((*steps[:2], changed), scene=REUSED, keys=keys)
        verify_right_sequence(steps, scene=REUSED, keys=keys)

    def test_right_cut(self):
        probes = {}
        stable_count = changed = same_color = 0
        for y in range(SIZE):
            for x in range(SIZE):
                if (x, y) not in right_mask():
                    continue
                stable_count += 1
                hits = intersections(x, y)
                full = next(iter(hits), None)
                cut = next((number for number in hits if
                            number // TRIANGLES_PER_FACE < CUT_SECTIONS), None)
                if full != cut:
                    self.assertGreaterEqual(full // TRIANGLES_PER_FACE, CUT_SECTIONS)
                    if cut is None:
                        changed += 1
                    else:
                        self.assertEqual(cut // TRIANGLES_PER_FACE, 0)  # B0 red behind red
                        same_color += 1
                if y == 32 and x in (38, 40, 45):
                    probes[x] = full, cut
        self.assertEqual(probes, {38: (11, 0), 40: (10, None), 45: (3, 3)})
        self.assertEqual((stable_count, changed, same_color), (4073, 31, 29))


if __name__ == "__main__":
    unittest.main()
