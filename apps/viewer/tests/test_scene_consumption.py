"""Check a copy projection and mutate real window receipts from the scripted RHI."""

from copy import deepcopy
import subprocess
import sys

from scene_consumption import Graph, check_frames, records, require


def check_statistics():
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


if __name__ == "__main__":
    check_statistics()
    check_recording(subprocess.check_output([sys.argv[1], "--record-courtyard", sys.argv[2]]))
