"""Read a single frozen set of scene bindings and compare its visibility with an external oracle.

The caller supplies independent creation records, admissible ordered reservations and ray hits.
read(name) must return (Frame, Source, bytes) from the observed binding, including the actual
resource version and byte range. Texture bytes are tightly packed RGBA8 in top-left row order.
This is a test adapter, not a capture format. Missing observations cannot be inferred from pixels.
"""

from collections import Counter
import math
import struct
from typing import NamedTuple


WORD = struct.Struct("<I")
ROW = struct.Struct("<4I")
INSTANCE = struct.Struct("<4I64xI12x")
GEOMETRY = struct.Struct("<4I32x")
DIRECTORY = struct.Struct("<8I")
SECTION = struct.Struct("<2I")
POSITION = struct.Struct("<3f")
MATERIAL = struct.Struct("<I12x4f")
BASE_COLOR = struct.Struct("<4f")
ARGUMENTS = struct.Struct("<3I")
MARKER_SIZE = 64
MARKER_ROW = struct.Struct(f"<{MARKER_SIZE}I")
EMPTY = (0, 0, 0, 0)
BACKGROUND = 0xffffffff
GROUP_SIZE = 16
LOCAL_BITS = 7


class Frame(NamedTuple):
    run: str
    scene: int
    publication: int
    revision: int
    view: int
    execution: int
    submission: tuple


class Source(NamedTuple):
    resource: int
    version: int
    offset: int
    size: int


class Handle(NamedTuple):
    slot: int
    generation: int


class Binding(NamedTuple):
    instance: Handle
    geometry: Handle
    section: int
    mapping: int
    material: Handle
    first: int
    count: int


class Hit(NamedTuple):
    binding: Binding
    triangle: int


class CreationKeys(NamedTuple):
    """Run-local handles mapped to unique birth keys and immutable resource creation keys."""
    instances: dict
    geometries: dict
    materials: dict


def check(condition, field):
    if not condition:
        raise ValueError(field)


def match(actual, expected, field):
    if actual != expected:
        raise ValueError(f"{field}: expected {expected}, got {actual}")


def element(data, layout, index, field):
    check(0 <= index < len(data) // layout.size, field)
    return layout.unpack_from(data, layout.size * index)


def geometry_section(storage, geometry, handle, section):
    generation, vertices, triangles, sections = element(
        geometry, GEOMETRY, handle.slot, "geometry slot")
    match(generation, handle.generation, "geometry generation")
    check(0 <= section < sections, "section")
    entry = element(storage, DIRECTORY, handle.slot, "geometry directory")
    epoch, base, length, flags, positions, indices, _, ranges = entry
    match(epoch, generation, "directory generation")
    check(flags & 1 and base >= len(geometry) // GEOMETRY.size * DIRECTORY.size and
          base % 16 == length % 16 == 0 and base + length <= len(storage), "geometry block")

    def stream(offset, layout, count, name):
        end = offset + layout.size * count
        check(offset % WORD.size == 0 and end <= length, name)
        return memoryview(storage)[base + offset:base + end]

    # The published geometry must be fully partitioned, even if the working prefix
    # stops before the last section or the caller requests a later section first.
    partitions = stream(ranges, SECTION, sections, "section range")
    cursor = 0
    for start, span in SECTION.iter_unpack(partitions):
        check(start == cursor and span and start + span <= triangles, "triangle range")
        cursor += span
    match(cursor, triangles, "section coverage")
    first, count = element(partitions, SECTION, section, "section")
    vertex_data = stream(positions, POSITION, vertices, "positions")
    index_data = stream(indices, WORD, triangles * 3, "indices")
    for corner in range(3 * first, 3 * (first + count)):
        index, = element(index_data, WORD, corner, "corner")
        position = element(vertex_data, POSITION, index, "vertex")
        check(all(map(math.isfinite, position)), "non-finite position")
    return first, count


def load_binding(item, tables):
    slot, section, generation, geometry_generation = item
    epoch, geometry_slot, version, flags, base = element(
        tables["instances"], INSTANCE, slot, "instance slot")
    check(epoch and epoch == generation and flags & 1, "instance generation or flags")
    check(version and version == geometry_generation, "instance geometry generation")
    geometry = Handle(geometry_slot, version)
    first, count = geometry_section(tables["geometryData"], tables["geometries"],
                                    geometry, section)
    mapping = base + section
    material, version, _, _ = element(tables["materialMaps"], ROW, mapping, "mapping slot")
    epoch, *color = element(tables["materials"], MATERIAL, material, "material slot")
    check(epoch and epoch == version, "material generation")
    check(all(map(math.isfinite, color)), "non-finite material")
    return Binding(Handle(slot, generation), geometry, section, mapping,
                   Handle(material, version), first, count)


def verify_materials(table, colors, keys):
    # Use the independent edit plan, including overrides with no surviving pixels.
    match(colors.keys(), keys.materials.keys(), "material plan")
    for handle, rgba in colors.items():
        check(type(rgba) is bytes and len(rgba) == 4, "material RGBA8")
        generation, *actual = element(table, MATERIAL, handle.slot, "material slot")
        check(generation and generation == handle.generation, "material generation")
        # Round the expected linear channels to the table ABI, before comparing. A nearby
        # float can produce the same 8-bit pixel while belonging to a different edit.
        expected = BASE_COLOR.pack(*(channel / 255 for channel in rgba))
        match(BASE_COLOR.pack(*actual), expected, f"material base color {handle}")


def validate_groups(groups, bindings, count):
    check(count <= len(groups), "group count")
    seen = set()
    cursor = 0
    while cursor < count:
        owner = groups[cursor][0]
        check(owner < len(bindings) and owner not in seen, "group owner")
        seen.add(owner)
        length = bindings[owner].count
        for offset in range(0, length, GROUP_SIZE):
            check(cursor < count, "short expansion")
            match(groups[cursor], (owner, offset, min(GROUP_SIZE, length - offset), 0),
                  f"group {cursor}")
            cursor += 1
    match(len(seen), len(bindings), "missing expansion")
    check(all(row == EMPTY for row in groups[count:]), "group tail")
    return groups[:count]


def decode(code, groups, bindings):
    """Consume only a validated expansion. WorkItem has no geometry slot."""
    check(0 <= code <= BACKGROUND, "invalid visibility word")
    if code == BACKGROUND:
        return None
    group, local = divmod(code, 1 << LOCAL_BITS)
    check(group < len(groups), "group outside effective range")
    owner, offset, count, _ = groups[group]
    check(local < count, "triangle outside group")
    binding = bindings[owner]
    return Hit(binding, binding.first + offset + local)


def aligned(hit, keys):
    if hit is None:
        return None
    binding, triangle = hit
    return (keys.instances[binding.instance], keys.geometries[binding.geometry],
            binding.section, triangle, keys.materials[binding.material])


def compare_runs(first, second):
    """Compare verified images for the same experiment, using the same stable pixel mask."""
    check(first and first.keys() == second.keys(), "stable pixel mask")
    for xy, expected in first.items():
        match(second[xy], expected, f"cross-Run identity {xy}")


def compare_group_members(first, second):
    """Compare verified partitions of the same retained set, including occluded members."""
    match(Counter(second), Counter(first), "cross-Run group membership")


def expected_image(bindings, references):
    if bindings in references:
        return references[bindings]
    # Report the first difference against the closest legal original order, before sorting.
    possible = list(references)
    for index, binding in enumerate(bindings):
        matching = [p for p in possible if index < len(p) and p[index] == binding]
        if not matching:
            alternatives = [p[index] for p in possible if index < len(p)]
            raise ValueError(f"reservation or scene binding at item {index}: "
                             f"got {binding}, allowed {alternatives}")
        possible = matching
    raise ValueError("incomplete reservation")


def capture_reader(frame, sources, read):
    def data(name, layout, count=None):
        check(name in sources, f"missing source {name}")
        try:
            observed, source, raw = read(name)
        except (KeyError, FileNotFoundError) as error:
            raise ValueError(f"missing observation {name}") from error
        match(observed, frame, f"{name} frame")
        match(source, sources[name], f"{name} source")
        check(isinstance(raw, bytes) and source.offset >= 0 and len(raw) == source.size and
              len(raw) % layout.size == 0, f"{name} range")
        if count is not None:
            match(len(raw), layout.size * count, f"{name} bytes")
        return raw

    return data


def validate_keys(keys):
    for table in keys:
        check(len(set(table.values())) == len(table), "ambiguous creation key")


def verified_work(frame, data, capacity, requested, group_capacity, references, keys,
                  material_colors):
    check(min(capacity, requested, group_capacity) >= 0, "dimensions")
    effective = min(requested, capacity)
    bucket = ROW.unpack(data("bucket.bin", ROW, 1))
    match(bucket, (requested, effective, requested - effective, int(requested > capacity)),
          "bucket")
    items = tuple(ROW.iter_unpack(data("items.bin", ROW, capacity)))
    check(all(row == EMPTY for row in items[effective:]), "item tail")
    bindings = groups = ()
    if group_capacity:
        count, errors, low, high = ROW.unpack(data("header.bin", ROW, 1))
        match(low | high << 32, frame.publication, "header publication")
        match(errors, 0, "header flags")
        layouts = dict(instances=INSTANCE, geometries=GEOMETRY, geometryData=WORD,
                       materialMaps=ROW, materials=MATERIAL)
        tables = {name: data(name + ".bin", layout) for name, layout in layouts.items()}
        if material_colors is not None:
            verify_materials(tables["materials"], material_colors, keys)
        bindings = tuple(load_binding(item, tables) for item in items[:effective])
        raw = data("groups.bin", ROW, group_capacity)
        groups = validate_groups(tuple(ROW.iter_unpack(raw)), bindings, count)
    else:
        match(effective, 0, "missing groups")

    # No shader-produced group, color or code selects the expected triangle.
    pixels = expected_image(bindings, references)
    validate_keys(keys)
    for binding in bindings:
        check(binding.instance in keys.instances and binding.geometry in keys.geometries and
              binding.material in keys.materials, "missing creation key")
    return items, bindings, groups, pixels


def verify_group_markers(frame, sources, read, *, capacity, requested, group_capacity,
                         references, keys, material_colors):
    """Check the isolated draw against its own ordered reservation and independent plan.

    Return one portable member per actual group, in group order. A row proves coverage,
    not how many identical writes landed there. Never infer a marker from a normal VB.
    """
    check(capacity > 0 and 0 < group_capacity <= MARKER_SIZE, "marker capacity")
    check(material_colors, "missing marker material plan")
    data = capture_reader(frame, sources, read)
    items, bindings, groups, _ = verified_work(
        frame, data, capacity, requested, group_capacity, references, keys, material_colors)
    # This fixture fits in one dispatch row, including the zero-group command.
    arguments = ARGUMENTS.unpack(data("arguments.bin", ARGUMENTS, 1))
    match(arguments, (len(groups), 1, 1), "marker arguments")
    image = data("markers.rgba", MARKER_ROW, MARKER_SIZE)
    members = []
    for g, row in enumerate(MARKER_ROW.iter_unpack(image)):
        if g >= len(groups):
            check(not any(row), f"marker tail row {g}")
            continue
        owner, offset, count, _ = groups[g]
        expected = (g + 1, *groups[g], *items[owner], len(groups),
                    frame.publication & 0xffffffff, frame.publication >> 32)
        for column, value in enumerate(expected):
            match(row[column], value, f"marker row {g} column {column}")
        check(not any(row[len(expected):]), f"marker padding row {g}")
        binding = bindings[owner]
        members.append((keys.instances[binding.instance], keys.geometries[binding.geometry],
                        binding.section, binding.first + offset, count,
                        keys.materials[binding.material]))
    return tuple(members)


def verify_visibility(frame, sources, read, *, capacity, requested, group_capacity, extent,
                      references, keys, material_colors=None):
    """Return stable, Run-independent hits after exact checks inside the current Run.

    references maps each legal ordered prefix (tuple of Binding) to an independent row-major
    sequence of allowed (Hit or None, RGBA bytes) pairs per pixel. A stable pixel has one pair.
    Register only orders justified by the input and, if available, the original reservation.
    Pass the independent Handle -> RGBA8 edit plan to check a bound material table. Omitting it
    preserves the legacy identity and pixel checks without attesting to material contents.
    """
    width, height = extent
    check(width > 0 and height > 0, "dimensions")
    data = capture_reader(frame, sources, read)
    _, bindings, groups, pixels = verified_work(
        frame, data, capacity, requested, group_capacity, references, keys, material_colors)
    match(len(pixels), width * height, "reference pixels")
    vb = data("visibility.rgba", WORD, width * height)
    color = data("color.rgba", WORD, width * height)
    stable = {}
    for index, (code,) in enumerate(WORD.iter_unpack(vb)):
        xy = index % width, index // width
        try:
            hit = decode(code, groups, bindings)
        except ValueError as error:
            raise ValueError(f"identity {xy} code {code:#x}: {error}") from error
        allowed = pixels[index]
        if not any(hit == target for target, _ in allowed):
            raise ValueError(f"identity {xy} code {code:#x} got {hit}, allowed {allowed}")
        actual = color[index * WORD.size:(index + 1) * WORD.size]
        if (hit, actual) not in allowed:
            raise ValueError(f"color {xy} got {actual!r}, allowed {allowed}")
        if hit is not None and material_colors is not None:
            # Detect a stale image even when the caller also supplied an old ray image.
            base = material_colors[hit.binding.material]
            match(actual, base[:3] + b"\xff", f"material pixel {xy}")
        if len(allowed) == 1:
            stable[xy] = aligned(hit, keys)
    return stable
