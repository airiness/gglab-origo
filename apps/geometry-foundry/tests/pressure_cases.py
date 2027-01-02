"""CPU-only checks. The alternate block order is a fixture, not a device observation."""

from copy import deepcopy
from itertools import product
from unittest.mock import patch
from pathlib import Path
import sys

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))
from check_offscreen import key
from check_pressure import INDICES, floats, positions
from check_pressure import CASES, Workload, bits, blocks, execution, schedule, snapshot, verify_result


def reject(label, action, reason=None):
    try:
        action()
    except (ValueError, KeyError) as error:
        if reason and reason not in str(error):
            raise AssertionError(f"{label}: {error}") from error
        return
    raise AssertionError(f"accepted {label}")


# Each compact string encodes map offsets 0..11. Neither case specifies
# the order in which an actual GPU must reserve the two blocks.
def rows(order):
    return [[i//6, i%6, 1, 1] for i in (int(digit, 16) for digit in order)]


for count in (0, 1, 5, 6, 7, 8, 11, 12):
    for order in ("0123456789ab", "6789ab012345"):
        blocks(rows(order[:count]), count)

for bad in ("01236789", "06172839", "54321067", "01234576", "12345067",
            "01234501", "01234568", "0123456", "012345678", "0123456c"):
    reject(bad, lambda: blocks(rows(bad), 8))


def example():
    # A separate tiny consumer fixture, with exact translations and
    # different material generations. The list starts with the second cube.
    edits = [dict(id=[10, i, 1], geometry=[10, 0, 1], override=[10, 2, 3] if i else None,
                  transform=bits(1,0,0,0, 0,1,0,0, 0,0,1,0, 2*i,0,0,1)) for i in range(2)]
    mesh = dict(sections=[[i, 1, [10, 1, 1]] for i in range(6)], indices=list(range(18)),
                positions=[bits(i, 0, 0) for i in range(18)])
    details = dict(run=91, publication=[10, 1, 6, 17], detailed=True, culling=False,
                   mapCapacity=12, capacity=8, fixed=rows("0123456789ab"), list=rows("6789ab01"),
                   statistics=dict(sequence=1, tested=2, passed=2, requested=12, effective=8,
                                   dropped=4, overflow=1, invalidInputs=0, numericFallbacks=0,
                                   invalidWorkItems=0), checks=[])
    for offset in (6, 7, 8, 9, 10, 11, 0, 1):
        slot, face = divmod(offset, 6)
        start = face*3
        details["checks"].append(dict(status=1, instance=[slot, 1], geometry=[0, 1], section=face,
            map=offset, material=[2, 3] if offset == 7 else [1, 1], range=[face, 1],
            indices=[start, start+1, start+2], local=bits(start, 0, 0, 1),
            world=bits(start+2*slot, 0, 0, 1)))
    return dict(run=91, scene=10, edits=edits, meshes=[mesh]), details


data, original = example()


def verify(result, detailed=True, capacity=8):
    pub = dict(sequence=1, revision=6, point=17, result=result)
    return verify_result(data, pub, capacity, detailed)


verify(original)
for field, wrong in (("run", 19), ("fixed", "missing"), ("culling", True), ("capacity", 12),
                     ("mapCapacity", 13), ("publication", [10, 2, 6, 17]), ("detailed", False)):
    reject(field, lambda: verify(dict(original, **{field: wrong})))
for field in original["statistics"]:
    result = deepcopy(original)
    result["statistics"][field] += 1
    reject(field, lambda: verify(result))
for name in ("fixed", "list", "checks"):
    for damage in ("missing", "extra", "reordered", "absent"):
        result = deepcopy(original)
        values = result[name]
        if damage == "missing":
            values.pop()
        elif damage == "extra":
            values.append(values[-1])
        elif damage == "reordered":
            values[0], values[1] = values[1], values[0]
        else:
            del result[name]
        reject(name+" "+damage, lambda: verify(result))
for name in ("fixed", "list"):
    for column in (2, 3):
        result = deepcopy(original)
        result[name][3][column] += 1
        reject("generation", lambda: verify(result))
for name, wrong in (("status", True), ("status", 0), ("geometry", [1, 1]), ("geometry", [0, 2]),
                    ("instance", [1, 2]), ("section", 2), ("map", 1), ("material", [1, 1]),
                    ("material", [2, 2]), ("range", [0, 1]), ("indices", [5, 4, 3]),
                    ("local", bits(4, 0, 0, 1)), ("world", bits(3, 0, 0, 1)),
                    ("world", bits(float("nan"), 0, 0, 1))):
    result = deepcopy(original)
    result["checks"][1][name] = wrong
    reject(name, lambda: verify(result))
stats = dict(original, detailed=False)
reject("statistics with checks", lambda: verify(stats, False))
for name in ("fixed", "list", "checks"):
    del stats[name]
verify(stats, False)
reject("statistics as Detailed", lambda: verify(stats))

# Frustum rejection clears A's map range. B keeps its slot, map base and checks.
right = Workload("outside", (7, .625), outside=True, in_frustum=(1,))
only_b = dict(original, culling=True, capacity=6, fixed=[[0]*4]*6 + rows("6789ab"),
              list=original["list"][:6], checks=original["checks"][:6],
              statistics=dict(original["statistics"], passed=1, requested=6, effective=6,
                              dropped=0, overflow=0))


def sparse(result):
    pub = dict(sequence=1, revision=6, point=17, result=result)
    verify_result(data, pub, 6, True, right)


sparse(only_b)
reject("moved fixed map", lambda: sparse(dict(only_b, fixed=rows("6789ab")+[[0]*4]*6)), "fixed map")
reject("culled block", lambda: sparse(dict(only_b, list=rows("012345"))), "empty block")
sparse(only_b)


def pass_record(index, name, command=None, groups=1):
    copy = name.startswith("Copy ") or name == "Upload geometry"
    return dict(index=index, name=name, copy=copy,
                dispatches=[] if copy else [[command or name, [groups, 1, 1]]])


def first_view():
    result = []
    for command in ("Clear scene table", "Scatter scene table"):
        for table in ("instances", "geometries", "materials", "material maps"):
            result.append(pass_record(len(result), f"{command} ({table})", command))
    result += [pass_record(8, "Clear geometry", groups=16), pass_record(9, "Upload geometry")]
    return result


def projection(names, busy):
    # The raster pass has no entry in this projection. A busy second view
    # uses the already resident tables and mesh.
    nodes = [] if busy else first_view()
    nodes += [pass_record(i, name) for i, name in enumerate(names, len(nodes)+1)]
    return dict(point=17, sequence=2 if busy else 1, execution=dict(point=17, passes=nodes))


def graph(names, capacity=8, detailed=True, busy=False):
    execution(projection(names, busy), detailed, capacity, busy)


fixed = ["Clear fixed work", "Build fixed work"]
generate = ["Clear compact work", "Append work", "Finalize work"]
consume = ["Clear work checks", "Consume work"]
metadata = ["Copy work counts", "Copy work bucket", "Copy work diagnostics"]
copies = ["Copy fixed work", "Copy compact work", *metadata, "Copy work checks"]
full = fixed + generate + consume + copies
graph(full)
graph(generate, detailed=False, busy=True)
graph(generate + metadata, detailed=False)
graph(fixed + generate + ["Copy fixed work"] + metadata, capacity=0)
graph(fixed + generate + consume, busy=True)
# Independent initialization, read-only consumers and copies may interleave.
graph(generate[:2] + ["Copy work counts", "Copy compact work"] + fixed +
      ["Copy fixed work", "Clear work checks", "Finalize work", "Copy work bucket",
       "Consume work", "Copy work checks", "Copy work diagnostics"])
graph(generate[:2] + ["Copy work diagnostics", "Copy work counts", "Finalize work",
                       "Copy work bucket"], detailed=False)

for producer, copy in (("Build fixed work", "Copy fixed work"),
                       ("Append work", "Copy compact work"), ("Append work", "Copy work counts"),
                       ("Finalize work", "Copy work bucket"), ("Consume work", "Copy work checks"),
                       ("Consume work", "Copy work diagnostics")):
    invalid = full.copy()
    invalid.remove(copy)
    invalid.insert(invalid.index(producer), copy)
    reject(copy, lambda: graph(invalid), copy)
# The real 17/23 swap moves both diagnostics and checks ahead of the consumer.
swapped = full.copy()
swapped[6], swapped[12] = swapped[12], swapped[6]
reject("early copies", lambda: graph(swapped), "Copy work checks")
reject("early bucket", lambda: graph(generate[:2] + ["Copy work bucket", "Finalize work",
       "Copy work counts", "Copy work diagnostics"], detailed=False), "Copy work bucket")
reject("budget copy", lambda: graph(fixed + generate + consume + ["Copy work checks"],
       busy=True), "unexpected pass")


def extra_node(names, capacity, detailed, busy):
    pub = projection(names, busy)
    nodes = pub["execution"]["passes"]
    execution(pub, detailed, capacity, busy)
    node = pass_record(nodes[-1]["index"]+1, "Postprocess", "Consume work")
    if busy:
        node.update(name="", copy=True, dispatches=[])
    nodes.append(node)
    reject("extra node", lambda: execution(pub, detailed, capacity, busy), "unexpected pass")
    nodes.pop()
    if not busy:
        nodes[0]["dispatches"].append(["Consume work", [1, 1, 1]])
        reject("hidden dispatch", lambda: execution(pub, detailed, capacity, busy), "dispatches")


extra_node(generate + metadata, 8, detailed=False, busy=False)
extra_node(fixed + generate + ["Copy fixed work"] + metadata, 0, detailed=True, busy=False)
extra_node(fixed + generate + consume, 8, detailed=True, busy=True)

zero = deepcopy(original)
zero.update(capacity=0, list=[], checks=[])
zero["statistics"].update(effective=0, dropped=12)
verify(zero, capacity=0)
for name in ("list", "checks"):
    reject(name, lambda: verify(dict(zero, **{name: {}}), capacity=0), name)
for field, wrong in (("invalidInputs", False), ("invalidWorkItems", False),
                     ("overflow", True), ("requested", 12.0), ("sequence", True)):
    result = deepcopy(original)
    result["statistics"][field] = wrong
    reject(field, lambda: verify(result), field)
reject("publication identity", lambda: verify(dict(original, publication=[10, True, 6, 17])),
       "publication")
for bad_state in ("false", 1):
    record = dict(capture=False, publications=[{}], attempts=[{}], closed=bad_state)
    reject("closed", lambda: list(schedule(record, "plain", None, None)), "closed")


def second_output(run, graph, submission):
    # The second publication still owns the image when its Work readback is refused.
    primary = dict(run=str(run), operation="4", graph="5", submission="6", point="2")
    output = dict(primary, graph=graph, submission=submission, point="4")
    pub = dict(sequence=2, graph=[5, 6], point=2, revision=6, color=1, bytes=0,
               counts=[0]*4, work="budget-full")
    publications = [dict(sequence=1, graph=[2, 3]), pub, dict(sequence=3, graph=[8, 9])]
    transform = bits(1,0,0,0, 0,1,0,0, 0,0,1,0, 2,0,0,1)
    record = dict(run=run, scene=1, publications=publications, attempts=[{}, dict(operation=4)],
                  output=dict(source=2, point=4), edits=[{}, dict(transform=transform)])
    publication = dict(scene="1", revision="6", sequence="2")
    binding = dict(instance=key(1), section=1, geometry=key(0), defaultMaterial=key(0),
                   overrideMaterial=key(1), effectiveMaterial=key(1))
    section = dict(binding=binding, mapSlot=7, rasterEnabled=True, upload=None,
                   objectToWorld=transform, firstTriangle=2, triangleCount=2,
                   indices=[4, 5, 6], position=bits(-.5, -.5, -.5), linearRgba=bits(0, 1, 0, 1))
    scene = dict(primary=primary, publication=publication, section=section, inputs="available",
                 uploadBytes="0", uploadCounts=["0"]*4, results=dict(check=None, counts=None))
    work = dict(state="budget-full", first=0, limit=0, counts=None, payload="absent", items=None)
    view = dict(scene=scene, work=work, publication=publication, primary=dict(id=primary),
                presentation="offscreen", color="1", output=dict(id=output, producer=primary, color="1"))
    snapshot(view, record, pub, None)
    return view, record, pub


second_output(91, "10", "11")
for graph_id, submission_id, field in (("8", "9", "graph"), ("8", "11", "graph"),
                                       ("10", "9", "submission"), ("2", "11", "graph"),
                                       ("10", "3", "submission"), ("5", "11", "graph"),
                                       ("10", "6", "submission")):
    reject("conflicting output "+field, lambda: second_output(91, graph_id, submission_id),
           "output "+field)
second_output(91, "10", "11")
second_output(92, "10", "11")
# Graph and submission identifiers have separate scopes.
second_output(92, "3", "8")

# Feed the same ordered cards to the decoder and the archived selected view.
# The independent oracle cuts two complete paper strips at position eight.
def paired(cards, skip=False):
    view, record, pub = second_output(91, "10", "11")
    matrix = record["edits"][1]["transform"]
    record.update(scene=1, meshes=[dict(positions=positions(1), indices=INDICES,
                  sections=[[i*2, 2, [1, 0, 1]] for i in range(6)])])
    record["edits"] = [dict(id=[1, i, 1], geometry=[1, 0, 1],
                       override=[1, 1, 1] if i else None, transform=matrix) for i in range(2)]
    details = deepcopy(original)
    details.update(publication=[1, 2, 6, 2], list=[], checks=[])
    details["statistics"]["sequence"] = 2
    pub.update(result=details, work="available")
    primary = view["primary"]["id"]
    view["work"] = dict(state="available", first=0, limit=8, payload="available",
                        counts=dict(requested=12, effective=8, primary=primary,
                                    publication=view["publication"]), items=details["list"])
    results = view["scene"]["results"]
    results["counts"] = [2, 2, 12, 0]
    next_face = [0, 0]
    for index, letter in enumerate(cards):
        slot = int(letter == "B")
        face = next_face[slot] + int(skip and index == 7)
        next_face[slot] += 1
        details["list"].append([slot, face, 1, 1])
        position = 6*slot + face
        indices = [4*face+i for i in range(3)]
        x, y, z = floats(record["meshes"][0]["positions"][indices[0]])
        local, world = bits(x, y, z, 1), bits(x+2, y, z, 1)
        details["checks"].append(dict(status=1, instance=[slot, 1], geometry=[0, 1],
            section=face, map=position, material=[int(position == 7), 1], range=[2*face, 2],
            indices=indices, local=local, world=world))
        if position == 7:
            results["check"] = dict(listIndex=index, instance=key(1), geometry=key(0),
                material=key(1), section=1, mapSlot=7, firstTriangle=2, triangleCount=2,
                indices=indices, localPosition=local, worldPosition=world)
    snapshot(view, record, pub, details["list"])
    verify_result(record, pub, 8, True)


def membership_only(items, count, lengths):
    # Mutation control confined to this test. Keep membership and uniqueness.
    if lengths != (6, 6) or len(items) != count or len(set(map(tuple, items))) != count or any(
            row not in rows("0123456789ab") for row in items):
        raise AssertionError("not a continuity-only mutation")


strips = ("A"*6, "B"*6)
allowed = {(a+b)[:8] for a, b in (strips, strips[::-1])}
orders = ["".join(cards) for cards in product("AB", repeat=8) if 2 <= cards.count("A") <= 6]
if len(orders) != 238:
    raise AssertionError("card enumeration")
for cards in orders:
    if cards in allowed:
        paired(cards)
    else:
        mismatch = next(i for i, pair in enumerate(zip(cards, cards[0]*6)) if pair[0] != pair[1])
        reject(cards, lambda: paired(cards), f"list[{mismatch}]")
with patch("check_pressure.blocks", membership_only):
    paired("AAAABBBB")
    paired("AAAAAABB", skip=True)
reject("paired splice", lambda: paired("AAAABBBB"), "list[4]")
reject("paired skip", lambda: paired("AAAAAABB", skip=True), "list[7]")
for cards in allowed:
    paired(cards)
print("238 synchronized orders, 2 legal. Without continuity both splice and skip pass."
      " Restored rejection at list[4] and list[7].")


# A has six sections. B has five. In particular B-first may end at A1,
# while the same capacity in the opposite order ends at B0.
short = (6, 5)
for count in (0, 1, 4, 5, 6, 7, 10, 11):
    for order in ("0123456789a", "6789a012345"):
        blocks(rows(order[:count]), count, short)
for bad in ("6789ab0", "6789012", "0123678", "6789a67", "0123457", "6789a10"):
    reject("unequal "+bad, lambda: blocks(rows(bad), 7, short))

# A cleared capacity tail is not part of the consumed prefix.
unwritten = dict(status=0, instance=[0, 0], geometry=[0, 0], material=[0, 0], map=0,
                 section=0, range=[0, 0], indices=[0]*3, local=[0]*4, world=[0]*4)
for plan, tested in (("empty", 0), ("disabled", 0), ("outside", 2)):
    case = CASES[plan]
    no_work = dict(original, capacity=1, fixed=[[0]*4]*12, list=[[0]*4], checks=[unwritten],
                   culling=plan=="outside", statistics=dict(original["statistics"], tested=tested,
                   passed=0, requested=0, effective=0, dropped=0, overflow=0))

    def no_demand(payload):
        pub = dict(sequence=1, revision=6, point=17, result=payload)
        if verify_result(data, pub, 1, True, case) != []:
            raise AssertionError("empty prefix expected")

    no_demand(no_work)
    for field, piece in (("list", "list tail"), ("checks", "check tail"), ("fixed", "fixed map")):
        damaged = deepcopy(no_work)
        damaged[field][0] = original[field][0]
        reject(field, lambda: no_demand(damaged), piece)
    reject("trimmed capacity", lambda: no_demand(dict(no_work, list=[])), "list length")
    reject("wrong tested", lambda: no_demand(dict(no_work, statistics=dict(
           no_work["statistics"], tested=1))), "counters")
    no_demand(no_work)

# All ten blocks fit. The command width is a property of capacity, not E.
ten = CASES["ten-cubes"]
reverse_blocks = [[slot, face, 1, 1] for slot in reversed(range(10)) for face in range(6)]
blocks(reverse_blocks, 60, (6,)*10)
reject("duplicate final block", lambda: blocks(reverse_blocks[:54]+reverse_blocks[:6],
                                                60, (6,)*10))
for capacity, expected_groups in ((63, 1), (64, 1), (65, 2)):
    pub = projection(full, False)
    nodes = {p["name"]: p for p in pub["execution"]["passes"]}
    for name in ("Clear scene table (material maps)", "Clear fixed work"):
        nodes[name]["dispatches"][0][1][0] = 2
    for name in ("Clear compact work", "Clear work checks", "Consume work"):
        nodes[name]["dispatches"][0][1][0] = expected_groups
    execution(pub, True, capacity, False, ten)
    dispatch = nodes["Consume work"]["dispatches"][0][1]
    dispatch[0] = 3 - expected_groups
    reject("wrong group count", lambda: execution(pub, True, capacity, False, ten),
           "Consume work dispatches")
    dispatch[0] = expected_groups
    execution(pub, True, capacity, False, ten)

verify(original)
print("Capacity sweep prefixes, tails, dispatches, consumption, identities and recovery passed")
