"""Offline checks of the shader wire format and a clipped work prefix. No device is used."""

import math
from pathlib import Path
import re
import struct
import unittest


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


def triangle(code, groups, sections):
    """Recover a standard triangle using the captured group order and original section table."""
    if code == BACKGROUND:
        return None
    group, local = divmod(code, 1 << LOCAL_BITS)
    if not 0 <= group < len(groups):
        raise ValueError("group")
    index, offset, count, reserved = groups[group]
    if reserved or not 0 <= index < len(sections):
        raise ValueError("entry")
    first, length = sections[index]
    if (not 0 <= offset < length or offset % TRIANGLES_PER_GROUP or
            count != min(TRIANGLES_PER_GROUP, length - offset) or local >= count):
        raise ValueError("triangle")
    return first + offset + local


# One cube of side 0.5 m at x=0.625 m, two metres down the camera's negative Z axis.
# Its Y translation cancels the camera height. Intersect local face planes directly.
YAW = math.tau * 3435967894806604 / (1 << 53)
C, S = fp32(0.5 * math.cos(YAW)), fp32(0.5 * math.sin(YAW))
X = 0.625
# Normal, horizontal and vertical unit axes, expressed as signed one-based axis indices.
FACES = ((1, -3, 2), (-1, 3, 2), (2, 1, -3), (-2, 1, 3), (3, 1, 2), (-3, -1, 2))


def axis(vector, direction):
    return vector[abs(direction) - 1] * (1 if direction > 0 else -1)


def intersections(x, y):
    half = SIZE / 2
    dx, dy = (x + 0.5 - half) / half, (half - y - 0.5) / half
    determinant = C * C + S * S
    origin = ((-X * C - 2 * S) / determinant, 0, (2 * C - X * S) / determinant)
    ray = ((dx * C + S) / determinant, 2 * dy, (dx * S - C) / determinant)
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


class VisibilityTests(unittest.TestCase):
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
        # A0..5 followed by B0..1. Reordering the second expansion changes only the local code.
        sections = [(TRIANGLES_PER_FACE * (i % len(FACES)), TRIANGLES_PER_FACE)
                    for i in range(len(FACES) + CUT_SECTIONS)]
        groups = [(i, 0, length, 0) for i, (_, length) in enumerate(sections)]
        self.assertEqual(triangle(0, groups, sections), 0)
        self.assertIsNone(triangle(BACKGROUND, [], []))
        self.assertEqual(triangle(WORD.unpack(bytes((129, 3, 0, 0)))[0], groups, sections), 3)
        self.assertEqual(triangle(1, groups[::-1], sections), 3)
        tail = [(0, 0, 16, 0), (0, 16, 1, 0)]
        self.assertEqual(triangle(15, tail, [(10, 17)]), 25)
        self.assertEqual(triangle(128, tail, [(10, 17)]), 26)
        for code in (16, 127, 129, 256, BACKGROUND - 1):
            with self.assertRaises(ValueError):
                triangle(code, tail, [(10, 17)])
        for bad in ((1, 0, 16, 0), (0, 1, 16, 0), (0, 0, 15, 0), (0, 0, 16, 1)):
            with self.assertRaises(ValueError):
                triangle(0, [bad], [(10, 17)])

    def test_same_color_does_not_identify_a_triangle(self):
        # The ray at (38, 32) hits B5 first. B0 is still red and has a different identity.
        self.assertEqual(intersections(38, 32), [11, 0])
        sections = [(TRIANGLES_PER_FACE * i, TRIANGLES_PER_FACE) for i in range(len(FACES))]
        groups = [(i, 0, length, 0) for i, (_, length) in enumerate(sections)]
        old_code = (5 << LOCAL_BITS) | 1
        self.assertEqual(triangle(old_code, groups, sections), 11)
        prefix = groups[:CUT_SECTIONS]
        with self.assertRaisesRegex(ValueError, "group"):
            triangle(old_code, prefix, sections)
        self.assertEqual(triangle(0, prefix, sections), 0)
        self.assertEqual(triangle(old_code, groups, sections), 11)

    def test_right_cut(self):
        segments = list(edges())
        probes = {}
        stable_count = changed = same_color = 0
        for y in range(SIZE):
            for x in range(SIZE):
                if not stable(x, y, segments):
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
