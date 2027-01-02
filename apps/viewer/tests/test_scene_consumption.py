"""Check a copy projection and mutate real window receipts from the scripted RHI."""

from copy import deepcopy
import subprocess
import sys

from courtyard_dynamics import AMBER, ORBIT, RING, camera, check_output, check_publication
from scene_consumption import (
    EXTENT, INITIAL_UPLOADS, MAPS, SCATTER_INPUT, WORK_SLOTS, Graph, check_frames, check_scene,
    check_work_slots, records, require, single,
)


def check_pending_delivery():
    # A full history can drain before or during close. Another submission
    # requires a delivery, even when the earlier outputs have all presented.
    def submit(sequence):
        return [dict(event="window-publication", sequence=sequence, geometryWorkStatus="Submitted"),
                dict(event="window-output", sceneSubmissionSequence=sequence)]

    def delivered(sequence):
        return dict(event="geometry-work", sequence=sequence)

    def close(count):
        return dict(event="work-settlement", pendingAtClose=count, pending=0)

    def reject(rows):
        try:
            check_work_slots(rows)
        except ValueError:
            return
        raise AssertionError("accepted invalid work history")

    full = [row for seq in range(1, WORK_SLOTS + 1) for row in submit(seq)]
    drain = [delivered(seq) for seq in range(1, WORK_SLOTS + 1)]
    extra = WORK_SLOTS + 1
    for count in range(WORK_SLOTS + 1):
        check_work_slots(full + drain + [close(count)])
    # A prior result can arrive while close retries the last presentation.
    retry = full[:-1] + drain[:1] + full[-1:] + drain[1:]
    check_work_slots(retry + [close(WORK_SLOTS)])
    check_work_slots(retry + [close(WORK_SLOTS - 1)])
    unobserved = submit(extra)
    unobserved[0]["geometryWorkStatus"] = "None"
    reject(full + drain + unobserved + [close(1)])
    reject(full + submit(extra) + drain + [delivered(extra), close(0)])
    reject(full + drain + [close(extra)])
    reject(full + drain[:-1] + [close(1)])
    reject(full + drain + [delivered(1), close(0)])
    reject(submit(1) + [delivered(1), close(2)])
    check_work_slots(full + drain[:1] + submit(extra) + drain[1:] + [delivered(extra), close(WORK_SLOTS)])


def check_statistics():
    check_pending_delivery()
    # This small projection isolates the copy and export links. The window
    # fixture below deliberately requests no work observations or readbacks.
    names = ("Work counts", "Work bucket", "Work diagnostics")
    sources = {name: dict(producer=i, version=1) for i, name in enumerate(names)}
    graph = dict(point=1, runSchemaVersion=5, commandSchemaVersion=1, commands=[],
                 passes=[dict(index=i, name=name) for i, name in enumerate(names)], resources=[], exports=[])
    for name, source in sources.items():
        index = len(graph["resources"])
        copy = len(names) + source["producer"]
        graph["resources"].extend([dict(name=name, origin=0), dict(name=name + " readback", origin=1)])
        graph["passes"].append(dict(index=copy, name="Copy " + name.lower(), kind=2, accesses=[
            dict(resource=index, mode=0, usage=6, stages=0, inputVersion=1, sources=[source]),
            dict(resource=index + 1, mode=1, usage=7, stages=0, inputVersion=0, outputVersion=1, sources=[]),
        ]))
        graph["exports"].append(dict(resource=index + 1, mode=0, usage=8, stages=0, inputVersion=1,
                                     sources=[dict(producer=copy, version=1)]))

    def reject(change):
        trial = deepcopy(graph)
        change(trial["passes"][len(names):], trial["exports"])
        try:
            Graph(trial, 1).readbacks(sources)
        except ValueError:
            return
        raise AssertionError(f"accepted broken copy at line {change.__code__.co_firstlineno}")

    def swap_targets(passes, _):
        a, b = (p["accesses"][1] for p in passes[:2])
        a["resource"], b["resource"] = b["resource"], a["resource"]

    Graph(graph, 1).readbacks(sources)
    reject(lambda p, e: e.pop(0))
    reject(swap_targets)
    reject(lambda p, e: p[0]["accesses"][1].update(outputVersion=2))
    reject(lambda p, e: p[0]["accesses"][1].update(usage=6))
    reject(lambda p, e: e[0].update(usage=6))
    reject(lambda p, e: e[0].update(inputVersion=2))
    reject(lambda p, e: e[0]["sources"][0].update(producer=p[1]["index"]))
    reject(lambda p, e: e[0]["sources"][0].update(version=2))
    Graph(graph, 1).readbacks(sources)


def check_recording(raw):
    rows = records(raw.decode())
    require(len(rows) == 18, "three launches, three publications and outcomes each")
    direct, mesh, empty = rows[:6], rows[6:12], rows[12:]
    for visit, producer, capacity in ((direct, "direct", 25), (mesh, "mesh", 25), (empty, "mesh", 0)):
        frames = check_frames(visit, True, producer, capacity)
        require([f["output"] is not None for f in frames] == [True, False, True], "no recovery")
        require(frames[0]["color"] < frames[1]["color"] < frames[2]["color"], "stale scripted slot")

    def reject(change, source=mesh, capacity=25):
        trial = deepcopy(source)
        change(trial)
        try:
            check_frames(trial, True, "mesh", capacity)
        except ValueError:
            return
        raise AssertionError(f"accepted incorrect receipt at line {change.__code__.co_firstlineno}")

    reject(lambda r: None, direct)
    reject(lambda r: r[0]["mesh"].update(groups=0))
    reject(lambda r: r[0]["mesh"].update(triangles=0))
    reject(lambda r: r[0]["mesh"].update(indirectDraws=True))
    reject(lambda r: r[0]["mesh"].update(indirectDraws=1), empty, 0)
    reject(lambda r: r[0].update(directionalLight=True))
    reject(lambda r: r[0].update(sceneProducer="direct"))
    reject(lambda r: r[0].update(draws=0))
    reject(lambda r: r[0].update(geometryWorkStatus="Submitted"))
    reject(lambda r: r[0]["graphSnapshot"]["commands"].pop(-2))
    reject(lambda r: r[0]["graphSnapshot"]["commands"][-1]["inputs"]["views"]["visibility"].update(access=0))
    reject(lambda r: r[0]["graphSnapshot"]["commands"][-2]["meshDraw"].update(offsetBytes=4))
    reject(lambda r: r[0]["graphSnapshot"]["commands"][-1]["inputs"]["uint32"].update(groupCapacity=1))

    def view(rows, name, role):
        commands = rows[0]["graphSnapshot"]["commands"]
        return next(c for c in commands if c["name"] == name)["inputs"]["views"][role]

    def bind_header_to_arguments(rows):
        slot = view(rows, "Finalize mesh draw", "arguments")["access"]
        view(rows, "Finalize mesh draw", "header")["access"] = slot

    reject(bind_header_to_arguments)
    reject(lambda r: view(r, "Append work", "counts").update(offsetBytes=4))
    reject(lambda r: view(r, "Finalize work", "bucket").update(access=0))
    reject(lambda r: view(r, "Clear mesh groups", "groups").update(kind=2))
    reject(lambda r: view(r, "Clear mesh groups", "counter").update(access=0))
    reject(lambda r: view(r, "Expand mesh groups", "groups").update(sizeBytes=16))
    reject(lambda r: view(r, "Expand mesh groups", "counter").update(strideBytes=4))
    reject(lambda r: view(r, "Finalize mesh draw", "arguments").update(strideBytes=16))
    reject(lambda r: view(r, "Draw mesh visibility", "groups").update(kind=3))
    reject(lambda r: view(r, "Resolve visibility", "items").update(sizeBytes=16))

    def redirect(graph, name, **fields):
        for stage in graph["passes"]:
            for access in stage["accesses"]:
                if graph["resources"][access["resource"]]["name"] == name and access["sources"]:
                    access["sources"][0].update(fields)
                    return
        raise AssertionError(name)

    reject(lambda r: redirect(r[0]["graphSnapshot"], "Mesh arguments", producer=1))
    reject(lambda r: redirect(r[0]["graphSnapshot"], "Visibility", producer=1))
    reject(lambda r: redirect(r[0]["graphSnapshot"], "Mesh groups", producer=1))
    reject(lambda r: redirect(r[0]["graphSnapshot"], "Work bucket", producer=1))
    reject(lambda r: redirect(r[0]["graphSnapshot"], "Mesh draw header", producer=1))
    reject(lambda r: redirect(r[1]["graphSnapshot"], "Scene Color", importedRevision=2))
    reject(lambda r: r[1]["graphSnapshot"]["commands"][0].update(accesses=[1]))
    reject(lambda r: r[1].update(scene=direct[1]["scene"]))
    reject(lambda r: r[1].update(sceneRevision=r[1]["sceneRevision"] + 1))
    reject(lambda r: r[3].update(outputSubmissionPoint=4))
    reject(lambda r: r.pop())
    reject(lambda r: r.append(r[-1]))
    reject(lambda r: r.extend(direct))
    check_frames(mesh, True, "mesh")


# One deterministic visit, with a skipped acquisition on the first translation.
# (selected slot, animation phase, writes one transform)
VISIT = ((RING, 0, False), (RING, 0, False), (RING, 0, False), (AMBER, 0, False),
         (AMBER, 0, True), (AMBER, 0, False), (RING, 2, True), (AMBER, 2, False),
         (AMBER, 2, True), (AMBER, 0, True), (AMBER, 0, False))


def check_visit(triples, producer):
    require(len(triples) == len(VISIT), "missing dynamic frame")
    prior = None
    last = last_write = scatter_base = 0
    for seq, ((frame, event, output), (slot, phase, changed)) in enumerate(zip(triples, VISIT), 1):
        require(frame["event"] == "window-publication" and event["event"] == "recorded-scene"
                and frame["animationPhaseSeconds"] == phase and frame["animationPlaying"] is (seq == 7)
                and frame["geometryWorkStatus"] == "None" and frame["hostRead"] is False
                and frame["graph"] is True and tuple(frame["extent"]) == EXTENT
                and (output["event"] == "window-no-output") == (seq == 5), "wrong dynamic operation")
        check_publication(frame, prior, changed, camera(ORBIT if seq == 2 else (0, 0)), slot)
        # Completing each output before submitting again reuses the same slot.
        require(not prior or frame["colorRevision"] > prior["colorRevision"], "stale scripted color")
        check_scene(frame, event["graph"], frame["point"], producer, MAPS, True, last_write,
                    scatter_base=scatter_base)
        # A read preserves the last writer's content revision on this table.
        if seq == 1 or changed:
            last_write = seq
            # Only this scripted visit always completes the previous slot.
            # Each batch writes once, then the graph advances the import state once.
            batches = len(INITIAL_UPLOADS) if seq == 1 else 1
            scatter_base += batches + 1
        last = check_output(frame, output, last, True)
        prior = frame


def check_dynamics(raw):
    rows = records(raw.decode())
    require(len(rows) == 6 * len(VISIT), "expected two dynamic visits")
    triples = [rows[i:i + 3] for i in range(0, len(rows), 3)]
    for producer, visit in (("direct-unlit", triples[:len(VISIT)]), ("mesh", triples[len(VISIT):])):
        check_visit(visit, producer)

        def reject(change):
            other = deepcopy(visit)
            change(other)
            try:
                check_visit(other, producer)
            except ValueError:
                return
            raise AssertionError(f"accepted stale frame at line {change.__code__.co_firstlineno}")

        def source(graph, stage, name):
            record = Graph(graph, graph["point"])
            _, read = record.access(record.stage(stage)["accesses"], name)
            return read["sources"][0]

        def drop_maps(graph):
            record = Graph(graph, graph["point"])
            index, _ = record.access(record.exports, "material maps")
            record.exports.pop(index)

        def command(graph, stage):
            index = Graph(graph, graph["point"]).stage(stage)["index"]
            return single((c for c in graph["commands"] if c["pass"] == index), stage)

        instances = "Scatter scene table (instances)"
        maps = "Scatter scene table (material maps)"
        clear = "Clear scene table (material maps)"

        def reuse_input(visit, frame, target, old_frame, old_table):
            old = source(visit[old_frame][1]["graph"], old_table, SCATTER_INPUT)
            source(visit[frame][1]["graph"], target, SCATTER_INPUT).update(importedRevision=old["importedRevision"])

        reject(lambda v: command(v[4][1]["graph"], instances).update(accesses=[1]))
        reject(lambda v: command(v[6][1]["graph"], instances).update(accesses=[1, 0]))
        reject(lambda v: reuse_input(v, 6, instances, 4, instances))
        reject(lambda v: reuse_input(v, 0, maps, 0, "Scatter scene table (materials)"))
        reject(lambda v: source(v[0][1]["graph"], maps, SCATTER_INPUT).update(version=1))
        reject(lambda v: command(v[0][1]["graph"], clear).update(groups=[0, 1, 1]))
        reject(lambda v: command(v[0][1]["graph"], clear).update(accesses=[]))

        def exchange(graph, left, right, projection="both"):
            record = Graph(graph, graph["point"])
            a, b = record.stage(left)["index"], record.stage(right)["index"]
            key, field = ("commands", "pass") if projection == "commands" else ("passes", "index")
            rows = graph[key]
            ids = [r[field] for r in rows]
            i, j = ids.index(a), ids.index(b)
            rows[i], rows[j] = rows[j], rows[i]
            if projection == "both":
                # Keep every draw in a multi-command pass together.
                order = {p["index"]: k for k, p in enumerate(rows)}
                graph["commands"].sort(key=lambda c: order[c["pass"]])

        reject(lambda v: exchange(v[0][1]["graph"], clear, maps, "commands"))
        reject(lambda v: exchange(v[0][1]["graph"], clear, maps, "passes"))
        reject(lambda v: exchange(v[0][1]["graph"], clear, maps))
        reader = "Append work" if producer == "mesh" else "Geometry Pass"
        reject(lambda v: exchange(v[4][1]["graph"], instances, reader))
        independent = deepcopy(visit)
        exchange(independent[0][1]["graph"], maps, "Scatter scene table (materials)")
        check_visit(independent, producer)

        # The skipped frame and its successor share a scene revision but own different colors.
        reject(lambda v: v[5][2].update(colorRevision=v[4][0]["colorRevision"]))
        reject(lambda v: source(v[5][2]["graphSnapshot"], "Composite scene color", "Scene Color").update(
            importedRevision=v[4][0]["colorRevision"]))
        reject(lambda v: v[5][2].update(sceneSubmissionSequence=v[4][0]["sequence"]))
        reject(lambda v: v[1][0].update(worldToView=v[0][0]["worldToView"]))
        reject(lambda v: v[3][0].update(revision=v[4][0]["revision"]))
        reject(lambda v: v[4][0].update(bytes=0))
        reject(lambda v: v[5][0].update(uploads=[1, 0, 0, 0]))
        reject(lambda v: v[6][0].update(animationPhaseSeconds=0))
        reject(lambda v: v[7][0].update(animationPlaying=True))
        reject(lambda v: v[8][0].update(geometryBytes=1))
        reject(lambda v: v[10][0].update(geometryWorkStatus="Submitted"))
        stage = "Resolve visibility" if producer == "mesh" else "Geometry Pass"
        reject(lambda v: source(v[5][1]["graph"], stage, "instances").update(importedRevision=1))
        reject(lambda v: source(v[6][1]["graph"], stage, "instances").update(producer=1))
        reject(lambda v: v[7][1].update(graph=v[6][1]["graph"]))
        reject(lambda v: drop_maps(v[8][1]["graph"]))
        check_visit(visit, producer)


if __name__ == "__main__":
    check_statistics()
    check_recording(subprocess.check_output([sys.argv[1], "--record-courtyard", sys.argv[2]]))
    check_dynamics(subprocess.check_output([sys.argv[1], "--record-dynamics", sys.argv[2]]))
