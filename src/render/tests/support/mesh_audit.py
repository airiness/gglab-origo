"""Independent graph contracts for the cube and mixed-section fixtures. No device access."""

from collections import defaultdict
import csv
import re
from typing import NamedTuple


def check(condition, message):
    if not condition:
        raise ValueError(message)


def validation(log):
    """Only the validation layer's enabled-settings block can authorize execution."""
    lines = [line.strip() for line in log.splitlines() if line.strip()]
    check(not re.search(r"VUID-|SYNC-HAZARD|Validation (?:Error|Warning)|"
                        r"\b(?:ERROR|WARNING)\s*[:|]|\bUNASSIGNED-|\bVK_ERROR_",
                        log, re.IGNORECASE), "validation failure")
    markers = [i for i, s in enumerate(lines)
               if re.fullmatch(r"Validation Information: \[ CURRENT-VALIDATION-ENABLED \]"
                               r"(?: \| MessageID = 0x[0-9a-fA-F]+)?", s)]
    check(len(markers) == 1, "missing or ambiguous validation layer report")
    i = markers[0] + 1
    check(lines[i:i+1] == ["vkCreateInstance(): Current Validation Enabled:"],
          "missing enabled settings")
    enabled = set()
    for line in lines[i+1:]:
        if not line.startswith("- "):
            break
        enabled.add(line[2:])
    for name in ("Core Checks", "Synchronization"):
        check(name in enabled, "missing enabled " + name)


def rows(path, columns, *, short=False):
    with path.open(encoding="utf-8", newline="") as stream:
        reader = csv.reader(stream, delimiter="\t", strict=True)
        fields = columns.split()
        check(next(reader, None) == fields, f"{path.name} columns")
        result = []
        for i, row in enumerate(reader, 2):
            # A scalar ends at value_or_access. View and access records carry the full suffix.
            check(len(row) == len(fields) or (short and len(row) == 6), f"{path.name}:{i} width")
            result.append(dict(zip(fields, row)))
        return result


def stable_id(name):
    # shaderc Manifest.cpp hashes the qualified program and variant names with FNV-1a.
    value = 14695981039346656037
    for byte in name.encode("ascii"):
        value = ((value ^ byte) * 1099511628211) & 0xffffffffffffffff
    return str(value)


GRAPH = "pass name access resource input output buffer offset size point"
INPUTS = ("command pass program variant field value_or_access resource input output name kind "
          "offset size stride mode usage stage")
TICKETS = "file resource version offset size pass boundary point scene publication revision execution"
FRAME = "scene publication revision point capacity indirect direct execution"
DRAWS = "command pass access resource version offset size allocation point scene publication revision execution"
ROOT = ("Scene View", "instances", "geometries", "materials", "material maps")
GEOMETRY = "Scene geometry"
ITEMS, COUNTS, BUCKET = "Compact work", "Work counts", "Work bucket"
GROUPS, COUNTER, HEADER, ARGS = "Mesh groups", "Mesh group counter", "Mesh draw header", "Mesh arguments"
VB, DEPTH, COLOR, OUTPUT = "Visibility", "Visibility Depth", "Geometry Color", "Scene Color"
MARK, MARKERS = "Mark mesh groups", "Group markers"
TEXTURES = {VB, DEPTH, COLOR, OUTPUT, MARKERS}
APPEND, FINAL = "Append work", "Finalize work"
CLEAR, EXPAND, SETTLE = "Clear mesh groups", "Expand mesh groups", "Finalize mesh draw"
DRAW, RESOLVE, PROCESS = "Mesh visibility", "Resolve visibility", "Process scene color"
# Descriptor kind, access mode, usage and shader stage are serialized as enum values.
SAMPLED, RAW, SRV, UAV = 0, 1, 2, 3
READ, WRITE, UPDATE = 0, 1, 2
ATTACHMENT, SAMPLE, RESOURCE, CONSTANT, STORAGE, INDIRECT = 0, 2, 3, 4, 5, 10
FRAGMENT, COMPUTE, MESH = 16, 32, 128
STAGES = {MESH: "Mesh", COMPUTE: "Compute", FRAGMENT: "Fragment"}
SCENE_BYTES = dict(zip(ROOT[1:], (192, 48, 64, 192)))
SCENE_BYTES.update({GEOMETRY: 4096, GROUPS: 12 * 16, ARGS: 12})
FIELDS = dict(geometryData=GEOMETRY, items=ITEMS, counts=COUNTS, bucket=BUCKET, counter=COUNTER,
              groups=GROUPS, header=HEADER, arguments=ARGS, indirect=ARGS, visibility=VB)
PROGRAMS = {
    APPEND: ("AppendWork", "counts", "frustumCulling capacity"),
    FINAL: ("FinalizeWork", "counts bucket", "capacity"),
    CLEAR: ("ClearMeshGroups", "groups counter", "groupCapacity"),
    EXPAND: ("ExpandMeshGroups", "geometryData items bucket groups counter", "capacity groupCapacity"),
    SETTLE: ("FinalizeMeshDraw", "counts bucket counter header arguments", "capacity groupCapacity"),
    DRAW: ("MeshVisibility", "geometryData items bucket groups header indirect", "capacity groupCapacity"),
    RESOLVE: ("ResolveVisibility", "geometryData items bucket groups header visibility",
              "capacity groupCapacity"),
    MARK: ("MeshGroupMarkers", "items bucket groups header indirect", "capacity groupCapacity"),
}


class Access(NamedTuple):
    index: int
    slot: int
    resource: int
    name: str
    version: int
    output: str
    size: int
    mode: int
    usage: int
    stage: int

    def location(self):
        return f"pass {self.index}.{self.slot}"

    def region(self):
        if self.name in TEXTURES:
            return ("depth" if self.name == DEPTH else "color") + " mip[0,1) layer[0,1)"
        return f"bytes[0,{self.size})"


def schedule(draw, edit, marked=False, public=False):
    """Expected pass order and pass-local tokens, independent of the recorded push indices."""
    color = OUTPUT if public else COLOR
    if edit:
        yield f"Scatter scene table ({edit})", ("Scene scatter input", edit), (edit,)
    compact = (ITEMS, COUNTS, "Work diagnostics")
    yield "Clear compact work", compact, compact
    yield APPEND, ROOT + compact, compact
    yield FINAL, (COUNTS, BUCKET), (BUCKET,)
    if draw:
        common = ROOT + (GEOMETRY, ITEMS, BUCKET, GROUPS)
        yield CLEAR, (GROUPS, COUNTER), (GROUPS, COUNTER)
        yield EXPAND, common + (COUNTER,), (GROUPS, COUNTER)
        yield SETTLE, ROOT + (COUNTS, BUCKET, COUNTER, HEADER, ARGS), (HEADER, ARGS)
        yield DRAW, (VB, DEPTH, ARGS) + common + (HEADER,), (VB, DEPTH)
        yield RESOLVE, (color,) + common + (HEADER, VB), (color,)
    else:
        yield DRAW, (VB,), (VB,)
        yield RESOLVE, (color,), (color,)
    if not public:
        yield PROCESS, (COLOR, OUTPUT), (OUTPUT,)
    if marked and draw:
        yield MARK, (MARKERS, ARGS, ITEMS, BUCKET, GROUPS, HEADER), (MARKERS,)


def usage(name, mode, label):
    if name in TEXTURES and mode == WRITE:
        return ATTACHMENT, 0
    if name == ARGS and mode == READ:
        return INDIRECT, 0
    stage = {DRAW: MESH, MARK: MESH, RESOLVE: FRAGMENT, PROCESS: FRAGMENT}.get(label, COMPUTE)
    if mode != READ:
        return STORAGE, stage
    if name in TEXTURES:
        return SAMPLE, stage
    return (CONSTANT if name == ROOT[0] else RESOURCE), stage


FULL = (0, 1)
# Capacity, surviving actors and enabled actors are fixed before reading any device bytes.
CASES = {
    "full": (12, FULL, 2), "half": (6, FULL, 2), "cut": (8, FULL, 2),
    "zero": (0, FULL, 2), "restored": (12, FULL, 2), "left": (6, (0,), 2),
    "right": (6, (1,), 2), "empty": (6, (), 2), "disabled": (12, (), 0),
    "reenabled": (12, FULL, 2),
}
RIGHT = ("right-full", "right-limited", "right-restored")
OFF = ("right-off", "right-off-limited", "right-off-restored")
LIMITS = (12, 2, 12)
EDIT = ("right-cyan", "right-green")
CASES.update({key: (capacity, (1,), 2) for key, capacity in zip(RIGHT, LIMITS)})
CASES.update({key: (12, (1,), 2) for key in EDIT})
ORIGINAL = ("direct", "full", "unobserved", "half", "cut", "zero", "restored", "left",
            "right", "empty", "disabled", "reenabled", "direct-after")
MARKER_CASES = ("direct", "full", "half", "cut", "zero", "restored", "empty", "disabled")
MIXED_GROUPS = 5
MIXED_CASES = {"full": 3, "two": 2, "one": 1, "zero": 0, "restored": 3, "empty": 3, "disabled": 3}
MIXED_OFF = {"off": "full", "off-two": "two", "off-restored": "restored"}


def mixed_order(marked):
    return ("direct", "full", "two", "one", "zero", "restored",
            *(() if marked else MIXED_OFF), "empty", "disabled")


# A separate session uses two live geometry slots. Both Direct publications
# happen before measurement, so both payloads are resident during rebind.
DYNAMIC_EDITS = ("swap", "red", "default", "cyan", "green", "original")
DYNAMIC_CAPACITY = {"full": 3, "two": 2, "one": 1, "zero": 0, "restored": 3}
DYNAMIC_CASES = {**DYNAMIC_CAPACITY, **dict.fromkeys(
    ("repeat", *DYNAMIC_EDITS, "moved", "centered", "outside", "fallback", "rejected", "home"), 3)}
DYNAMIC_OFF = {"off-" + name: name for name in (*DYNAMIC_CAPACITY, *DYNAMIC_EDITS)}
DYNAMIC_DIRECT = ("warm", "direct", "direct-after")


def dynamic_order(marked):
    return ("warm", "direct", *DYNAMIC_CASES, *(() if marked else DYNAMIC_OFF), "direct-after")


def scatter(case, marked=False, mixed=False, dynamic=False):
    if dynamic:
        edit = DYNAMIC_OFF.get(case, case)
        if edit in ("swap", "original", "fallback", "rejected"):
            return "instances", 16 + 96
        if edit in ("red", "default"):
            return "material maps", 16 + 16
        if edit in ("cyan", "green"):
            return "materials", 16 + 32
        return None, 0
    if mixed and case in ("empty", "disabled"):
        return "instances", 16 + SCENE_BYTES["instances"] // 2
    instances = {"left": 1, "right": 2, "empty": 2 if marked else 1, "disabled": 2,
                 "reenabled": 2, "right-full": 1}
    if case in instances:
        return "instances", instances[case] * (16 + SCENE_BYTES["instances"] // 2)
    if case in EDIT:
        return "materials", 16 + SCENE_BYTES["materials"] // 2
    return None, 0


# PreparedSceneView uploads SceneViewConstants. DeviceDescriptors clamps the exposed
# power-of-two alignment and constant range to the bindless ABI.
VIEW_CONSTANT_BYTES = 144
MIN_CONSTANT_ALIGNMENT = 256
MAX_CONSTANT_BYTES = 65536


def view_size(alignment, limit=MAX_CONSTANT_BYTES):
    check(alignment >= MIN_CONSTANT_ALIGNMENT and alignment & (alignment - 1) == 0,
          "constant alignment")
    size = (VIEW_CONSTANT_BYTES + alignment - 1) // alignment * alignment
    check(size <= limit <= MAX_CONSTANT_BYTES, "constant range")
    return size


def graph(records, frame, capacity, draw, edit, scatter_bytes, alignment, marked=False,
          mixed=False, dynamic=False, public=False):
    ids, versions, passes = {}, defaultdict(int), {}
    sizes = dict(SCENE_BYTES, **{"Scene scatter input": scatter_bytes, ITEMS: max(1, capacity) * 16})
    sizes[ROOT[0]] = view_size(alignment)
    if dynamic:
        sizes["geometries"] = 2 * SCENE_BYTES["geometries"]
    if mixed:
        sizes[GROUPS] = MIXED_GROUPS * 16
    current = iter(records)
    for index, (label, names, writes) in enumerate(schedule(draw, edit, marked, public)):
        accesses = passes[label] = {}
        for slot, name in enumerate(names):
            row = next(current, None)
            why = f"graph {label}.{name}"
            check(row and row["name"] == label and row["buffer"] == name, why)
            resource = int(row["resource"])
            check(resource >= 0 and ids.setdefault(name, resource) == resource, why + " resource")
            size = 64 * 64 * 4 if name in TEXTURES else sizes.get(name, 16)
            mode = READ
            if name in writes:
                mode = UPDATE if label in (APPEND, EXPAND) or name == edit else WRITE
            version = versions[name]
            if mode != READ:
                versions[name] += 1
            output = str(versions[name]) if mode != READ else "-"
            expected = (index, label, slot, resource, version, output, name, 0, size, frame.submission[1])
            check(list(row.values()) == list(map(str, expected)), why + " version, range or point")
            accesses[name] = Access(index, slot, resource, name, version, output, size, mode,
                                    *usage(name, mode, label))
    check(next(current, None) is None and len(set(ids.values())) == len(ids), "extra graph access or alias")
    return passes


def check_binding(row, a, field):
    token = field in ("access", "indirect")
    if token:
        kind, stride = -1, 0
    elif a.name == VB:
        kind, stride = SAMPLED, 0
    elif a.name == GEOMETRY:
        kind, stride = RAW, 0
    else:
        kind, stride = (SRV if a.mode == READ else UAV), (4 if a.name == ARGS else 16)
    size = 0 if a.name in TEXTURES else a.size
    expected = (a.slot, a.resource, a.version, a.output, a.name, kind, 0, size, stride,
                a.mode, a.usage, a.stage)
    check(list(row.values())[5:] == list(map(str, expected)),
          f"binding {a.index}.{field} expected {a.name} token {a.slot} range [0,{size})")


def bindings(records, passes, capacity, draw, mixed=False):
    expected = {}
    values = {"capacity": capacity, "frustumCulling": 1,
              "groupCapacity": MIXED_GROUPS if mixed else 12}
    for label, (program, views, scalars) in PROGRAMS.items():
        if label == MARK and MARK not in passes:
            continue
        if not draw and label not in (APPEND, FINAL):
            continue
        accesses = passes[label]
        index = next(iter(accesses.values())).index
        fields = {name: accesses[FIELDS[name]] for name in views.split()}
        fields.update({name: values[name] for name in scalars.split()})
        # Depth belongs to the render pass. Every other access has a command token.
        fields.update({("access", str(a.slot)): a for a in accesses.values() if a.name != DEPTH})
        qualified = ("SceneTestShaders::" if label == MARK else "SceneShaders::") + program
        expected[str(index)] = (stable_id("program:" + qualified),
                                stable_id("variant:" + qualified + "::default"), fields)
    for row in records:
        p, field = row["pass"], row["field"]
        check(p in expected and row["command"] == p, "unexpected command or pass")
        program, variant, fields = expected[p]
        check((row["program"], row["variant"]) == (program, variant), f"command {p} program")
        key = (field, row["value_or_access"]) if field == "access" else field
        check(key in fields, f"unexpected or repeated command field {p}.{key}")
        a = fields.pop(key)
        if isinstance(a, Access):
            check_binding(row, a, field)
        else:
            check(len(row) == 6 and row["value_or_access"] == str(a), f"scalar {p}.{field}")
    for p, (_, _, missing) in expected.items():
        check(not missing, f"missing consumption {p} {list(missing)}")


UAV_SCOPE = "ShaderReadWrite@Compute"
COPY_SCOPE = "CopyRead@Copy"
ATTACH = "ColorAttachmentWrite@ColorAttachmentOutput"
SAMPLE_SCOPE = "ShaderRead@Fragment"


def shader_readers(stages):
    order = ("Vertex", "Fragment", "Compute", "Mesh")
    return "ShaderRead@" + "|".join(stage for stage in order if stage in stages)


def resources(capacity, draw, observed, mixed=False):
    # Every transient here is a GPU-only UAV. GeometryWork and MeshWork allocate in
    # this order. Capture adds CopySource only to the resources actually requested.
    yield ITEMS, max(1, capacity) * 16, True, observed
    yield COUNTS, 16, True, True
    yield "Work diagnostics", 16, False, True
    yield BUCKET, 16, True, True
    if draw:
        yield COUNTER, 16, True, False
        yield GROUPS, MIXED_GROUPS * 16 if mixed else SCENE_BYTES[GROUPS], True, observed
        yield HEADER, 16, True, observed
        yield ARGS, SCENE_BYTES[ARGS], False, observed


def prior_readers(target, marked=False, mixed=False, dynamic=False, public=False):
    """Replay the fixed requests, including uncaptured frames, without reading a trace.

    Each frame completes before the next acquisition. The nth allocation with the
    same size and usage takes the nth matching pool entry. Names are not pool keys.
    A present key with no readers still has a writer. An absent key is fresh.
    """
    slots = {}
    tables = {name: set() for name in ROOT[1:] + (GEOMETRY,)}
    order = MARKER_CASES if marked else ORIGINAL + RIGHT + OFF + EDIT
    if mixed:
        order = dynamic_order(marked) if dynamic else mixed_order(marked)
    for case in order:
        if case in DYNAMIC_DIRECT:
            for stages in tables.values():
                stages.add("Vertex")
            continue
        if dynamic:
            capacity = DYNAMIC_CASES[DYNAMIC_OFF.get(case, case)]
            enabled = True
        elif mixed:
            capacity = MIXED_CASES[MIXED_OFF.get(case, case)]
            enabled = case != "disabled"
        elif case in CASES:
            capacity, _, enabled = CASES[case]
        else:
            capacity = 12 if case == "unobserved" else LIMITS[OFF.index(case)]
            enabled = 2
        draw = bool(capacity and enabled)
        edit, _ = scatter(case, marked, mixed, dynamic)
        previous = {name: shader_readers(stages) if stages else None
                    for name, stages in tables.items()}
        if edit:
            tables[edit].clear()
        if case == target:
            # Observation precedes resolve. The new version has no pre-scatter readers.
            copies = {name: shader_readers(stages | {"Compute", "Mesh"})
                      for name, stages in tables.items()}
        readers = defaultdict(set)
        for label, names, writes in schedule(draw, edit, marked, public):
            for name in names:
                if name not in writes and name not in TEXTURES and name != ARGS:
                    _, stage = usage(name, READ, label)
                    readers[name].add(STAGES[stage])
        for name in tables:
            tables[name].update(readers[name])
        ordinal = defaultdict(int)
        observed = case in (DYNAMIC_CASES if dynamic else MIXED_CASES if mixed else CASES)
        for name, size, srv, copy in resources(capacity, draw, observed and not public, mixed):
            spec = (size, srv, copy, name == ARGS)
            key = spec, ordinal[spec]
            ordinal[spec] += 1
            if key in slots:
                previous[name] = slots[key]
            slots[key] = "IndirectArgumentRead@DrawIndirect" if name == ARGS else (
                shader_readers(readers[name]) if readers[name] else None)
        if case == target:
            return previous, copies
    raise ValueError("unknown capture " + target)


class Synchronization:
    """Join DumpSynchronization's hazard IDs to exact producer and consumer locations."""

    def __init__(self, lines, accesses, *, idle_geometry=False):
        self.edges = {}
        self.barriers = defaultdict(list)
        resources = {a.resource: a.region() for a in accesses}
        if idle_geometry:
            # Zero capacity retains geometry residency after the four scene tables. No
            # pass reads it, so the import-to-export edge has no graph.tsv row.
            check(4 not in resources, "unexpected use of idle geometry")
            resources[4] = f"bytes[0,{SCENE_BYTES[GEOMETRY]})"
        places = {a.location(): a.resource for a in accesses}
        by_id = {}
        for line in lines:
            header = re.fullmatch(r"h(\d+) (RAW|WAR|WAW|layout|visibility) r(\d+) (.+?) "
                                  r"((?:pass|import|observation) .+?) -> (.+)", line)
            if header:
                index, kind, resource, region, start, end = header.groups()
                resource = int(resource)
                key = (kind, resource, start, end)
                if start.startswith("import "):
                    check(start == f"import {resource}", "hazard import endpoint " + line)
                check(index == str(len(by_id)) and key not in self.edges and
                      resources.get(resource) == region, "hazard range or ID " + line)
                for endpoint in (start, end):
                    if endpoint.startswith("pass "):
                        check(places.get(endpoint) == resource, "hazard endpoint " + line)
                self.edges[key] = "h" + index
                by_id["h" + index] = resource
                continue
            barrier = re.fullmatch(r"barrier r(\d+) (.+?) (before p\d+|at export|"
                                   r"(?:before|after) observation \d+) (.+?)((?: h\d+)+)", line)
            check(barrier, "malformed synchronization " + line)
            resource, region, where, scopes, ids = barrier.groups()
            resource = int(resource)
            links = ids.split()
            check(resources.get(resource) == region and len(links) == len(set(links)) and
                  all(by_id.get(i) == resource for i in links), "barrier links or range " + line)
            self.barriers[resource, where].append((scopes, set(links)))

    def edge(self, kind, a, start, end):
        key = (kind, a.resource, start, end)
        check(key in self.edges, f"missing {a.name} hazard {key}")
        return self.edges[key]

    def require(self, a, where, scopes, links):
        check((scopes, set(links)) in self.barriers[a.resource, where],
              f"barrier {a.name} {where} {scopes} {links}")

    def overwrite(self, a, previous):
        """Match all edges from this import and exactly the scopes attached to them."""
        start = f"import {a.resource}"
        end = a.location()
        kinds = set()
        scopes = set()
        if a.name in previous:
            kinds.add("WAW")
            scopes.add(UAV_SCOPE)
            if a.mode == UPDATE:
                kinds.add("RAW")
            reader = previous[a.name]
            if reader:
                kinds.add("WAR")
                scopes.add(reader)
        edges = {kind: link for (kind, resource, src, dst), link in self.edges.items()
                 if resource == a.resource and src == start and dst == end}
        check(edges.keys() == kinds, f"overwrite hazards {a.name} {start} -> {end}")
        links = set(edges.values())
        observed = self.barriers[a.resource, f"before p{a.index}"]
        expected = [(f"{scope} -> {UAV_SCOPE}", links) for scope in scopes]
        check(len(observed) == len(expected) and all(b in observed for b in expected),
              f"overwrite barriers {a.name} {start} -> {end} expected {expected}")

    def attachment(self, a, case):
        # The two transient color images are new on the first observed frame.
        # A static clear leaves the visibility image in attachment layout.
        if a.name == DEPTH:
            layout, scope = "DepthAttachment", "DepthAttachmentReadWrite@DepthTests"
            before, source, kinds = layout, scope, ("WAW",)
        else:
            layout, scope = "ColorAttachment", ATTACH
            if case == "full" and a.name in (VB, COLOR, MARKERS):
                before, source, kinds = "Undefined", "None@None", ("layout",)
            elif a.name == MARKERS or (case in ("restored", "reenabled") and a.name == VB):
                before, source, kinds = layout, scope, ("WAW",)
            else:
                before, source, kinds = "ShaderReadOnly", SAMPLE_SCOPE, ("WAW", "WAR", "layout")
        links = [self.edge(k, a, f"import {a.resource}", a.location()) for k in kinds]
        self.require(a, f"before p{a.index}", f"{before} -> {layout} {source} -> {scope}", links)

    def sampled(self, a, end, where, restored=None):
        ids = [self.edge(k, a, a.location(), end) for k in ("RAW", "layout")]
        if restored:
            ids.append(self.edge("visibility", a, restored, end))
        self.require(a, where, f"ColorAttachment -> ShaderReadOnly {ATTACH} -> {SAMPLE_SCOPE}", ids)

    def copy(self, a, number, start, readers):
        point = f"observation {number}"
        restore = f"observation restore {number}"
        read = self.edge("RAW", a, start, point)
        if a.name in TEXTURES:
            layout = self.edge("layout", a, start, point)
            self.require(a, "before " + point, f"ColorAttachment -> CopySource {ATTACH} -> {COPY_SCOPE}",
                         [read, layout])
            self.require(a, "after " + point, f"CopySource -> ColorAttachment {COPY_SCOPE} -> {ATTACH}",
                         [self.edge("layout", a, point, restore)])
        else:
            done = self.edge("visibility", a, point, restore)
            original = "CopyWrite@Copy" if a.name == GEOMETRY else UAV_SCOPE
            self.require(a, "before " + point, f"{original} -> {COPY_SCOPE}", [read])
            self.require(a, "after " + point, f"{COPY_SCOPE} -> {original}", [done])
            if a.name in ROOT or a.name == GEOMETRY:
                self.require(a, "before " + point, f"{readers[a.name]} -> {COPY_SCOPE}", [read])
                self.require(a, "after " + point,
                             f"{COPY_SCOPE} -> ShaderRead@Vertex|Fragment|Compute|Mesh", [done])
        return restore


def synchronize(lines, passes, tickets, case, marked=False, mixed=False, dynamic=False, public=False):
    accesses = [a for group in passes.values() for a in group.values()]
    resident = case != "disabled"
    sync = Synchronization(lines, accesses, idle_geometry=resident and EXPAND not in passes)
    previous, readers = prior_readers(case, marked, mixed, dynamic, public)
    writers = {}
    first = {}
    for a in accesses:
        name = a.name
        if name in TEXTURES and a.mode == WRITE:
            sync.attachment(a, case)
        if name in TEXTURES or name in ("Scene View", "Scene scatter input"):
            continue
        if a.mode != READ and not a.version:
            sync.overwrite(a, previous)
        if a.mode != WRITE:
            start = writers.get(name, f"import {a.resource}")
            end = a.location()
            raw = sync.edge("RAW", a, start, end)
            where = f"before p{a.index}"
            if a.mode == UPDATE and name not in ROOT:
                waw = sync.edge("WAW", a, start, end)
                sync.require(a, where, f"{UAV_SCOPE} -> {UAV_SCOPE}", [raw, waw])
            elif a.mode == READ and name in writers and name not in first:
                # One combined barrier on the first reader can cover later readers. Each
                # of them still needs its own RAW edge from the same writer.
                first[name] = a
                visible = sync.edge("visibility", a, start, end)
                if name == ARGS:
                    target = "IndirectArgumentRead@DrawIndirect"
                elif name in ROOT:
                    target = "ShaderRead@Vertex|Fragment|Compute|Mesh"
                else:
                    stages = {r.stage for r in accesses if r.name == name and r.mode == READ}
                    target = "ShaderRead@" + "|".join(v for k, v in sorted(STAGES.items()) if k in stages)
                sync.require(a, where, f"{UAV_SCOPE} -> {target}", [raw, visible])
        if a.mode != READ:
            writers[name] = a.location()

    # Capture requests are scheduled in pass order, including pre-resolve scene tables.
    restored = {}
    for number, a in enumerate(tickets):
        origin = a.location() if a.output != "-" else writers.get(a.name, f"import {a.resource}")
        restored[a.name] = sync.copy(a, number, origin, readers)
    for label, name, consumer in ((DRAW, VB, RESOLVE), (RESOLVE, COLOR, PROCESS)):
        if consumer in passes and name in passes[consumer]:
            read = passes[consumer][name]
            sync.sampled(passes[label][name], read.location(), f"before p{read.index}", None if public else restored[name])
    # With mesh geometry present it is exported before the scene color.
    sync.sampled(passes[RESOLVE if public else PROCESS][OUTPUT], "export 1" if resident else "export 0", "at export")


def indirect(records, passes, frame):
    """Check every accepted RHI indirect command, including the independent marker pass."""
    commands = [passes[label][ARGS] for label in (DRAW, MARK)
                if label in passes and ARGS in passes[label]]
    check(len(records) == len(commands), "indirect command count")
    allocation = None
    for row, access in zip(records, commands):
        if allocation is None:
            allocation = int(row["allocation"])
            check(0 < allocation < (1 << 64) - 1, "invalid indirect allocation")
        expected = (access.index, access.index, access.slot, access.resource, access.version,
                    0, 12, allocation, frame.submission[1], frame.scene, frame.publication,
                    frame.revision, frame.execution)
        check(list(row.values()) == list(map(str, expected)), "indirect source, range or submission")


def audit(directory, frame, capacity, draw, alignment, *, marked=False, command_file=False, mixed=False,
          dynamic=False, public=False):
    case = directory.name
    mixed = mixed or dynamic
    edit, size = scatter(case, marked, mixed, dynamic)
    passes = graph(rows(directory / "graph.tsv", GRAPH), frame, capacity, draw, edit, size, alignment,
                   marked, mixed, dynamic, public)
    bindings(rows(directory / "bindings.tsv", INPUTS, short=True), passes, capacity, draw, mixed)
    if marked or mixed or command_file or (directory / "draws.tsv").exists():
        indirect(list(rows(directory / "draws.tsv", DRAWS)), passes, frame)

    if public:
        synchronize((directory / "sync.txt").read_text(encoding="utf-8").splitlines(), passes, [], case,
                    mixed=mixed, dynamic=dynamic, public=True)
        return

    # Independent ticket plan. Derive the source from the checked producer (or the actual
    # resolve input for tables), never from the copy's own version and length.
    plan = [(APPEND, COUNTS, "counts.bin"), (APPEND, ITEMS, "items.bin" if capacity else "storage.bin")]
    if dynamic:
        plan.append((APPEND, "Work diagnostics", "diagnostics.bin"))
    plan.append((FINAL, BUCKET, "bucket.bin"))
    if draw:
        plan += [(EXPAND, GROUPS, "groups.bin"), (SETTLE, HEADER, "header.bin"),
                 (SETTLE, ARGS, "arguments.bin")]
    plan.append((DRAW, VB, "visibility.rgba"))
    if draw:
        plan += [(RESOLVE, name, file) for name, file in zip(
            ROOT[1:] + (GEOMETRY,), ("instances.bin", "geometries.bin", "materials.bin",
                                   "materialMaps.bin", "geometryData.bin"))]
    plan.append((RESOLVE, COLOR, "color.rgba"))
    if marked and draw:
        plan.append((MARK, MARKERS, "markers.rgba"))
    tickets = [passes[label][name] for label, name, _ in plan]
    synchronize((directory / "sync.txt").read_text(encoding="utf-8").splitlines(),
                passes, tickets, case, marked, mixed, dynamic)
    return {file: a for (_, _, file), a in zip(plan, tickets)}
