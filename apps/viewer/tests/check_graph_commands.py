"""Exercise the Viewer command archive and its legacy reader without a device."""

import copy
import json
import subprocess
import sys

from run_courtyard_capture import read_commands, read_direct_commands
from viewer_test_support import require


def main():
    raw = subprocess.check_output([sys.argv[1], "--graph-commands"])
    graph = json.loads(raw)
    expected = [
        {"kind": "dispatch", "name": "Prepare", "pass": 0, "accesses": [0], "groups": [3, 4, 5]},
        {"kind": "draw", "name": "Render", "pass": 1, "accesses": [0],
         "draw": dict(firstVertex=6, vertexCount=12, firstInstance=2, instanceCount=7)},
        {"kind": "mesh-indirect", "name": "Render", "pass": 1, "accesses": [0, 2, 1],
         "inputs": dict(programId="71", variantId="89", uint32=dict(capacity=13), views={}),
         "meshDraw": dict(argumentAccess=2, offsetBytes=4_294_967_348, sizeBytes=12,
                          viewport=dict(x=1.25, y=2.5, width=96.75, height=64.5),
                          scissor=dict(x=3, y=4, width=91, height=57))},
    ]
    require(graph["runSchemaVersion"] == 5 and graph["commandSchemaVersion"] == 1
            and graph["commands"] == expected and read_commands(graph) == expected,
            "Changed Viewer command projection")
    legacy = copy.deepcopy(graph)
    del legacy["commandSchemaVersion"]
    legacy["commands"] = [{k: v for k, v in cmd.items() if k != "kind"} for cmd in expected[:2]]
    require(read_direct_commands(legacy) == expected[:2], "Lost legacy command support")

    def reject(source, mutate, reason, reader=read_commands):
        damaged = copy.deepcopy(source)
        mutate(damaged)
        try:
            reader(damaged)
        except ValueError as error:
            require(reason in str(error), f"Unexpected failure: {error}")
        else:
            raise ValueError(f"Accepted bad {reason}")
        require(read_commands(source) == (expected if source is graph else expected[:2]),
                "Correct command archive did not recover")

    reject(graph, lambda g: g.update(commandSchemaVersion=True), "command schema")
    reject(graph, lambda g: g.update(commandSchemaVersion=2), "command schema")
    reject(graph, lambda g: g.update(runSchemaVersion=6), "run schema")
    reject(graph, lambda g: g.pop("commandSchemaVersion"), "legacy")
    reject(legacy, lambda g: g["commands"][0].update(groups=None), "dispatch")
    reject(legacy, lambda g: g["commands"][1].update(groups=[1, 2, 3]), "legacy")
    reject(graph, lambda g: g["commands"][2].update(kind="future"), "kind")
    reject(graph, lambda g: g["commands"][2].update(kind="draw"), "payload")
    reject(graph, lambda g: g["commands"][1].pop("kind"), "kind")
    reject(graph, lambda g: g["commands"][2].update(groups=[1, 1, 1]), "payload")
    for index in (False, 0.0):
        reject(graph, lambda g: g["passes"][0].update(index=index), "pass index")
        reject(graph, lambda g: g["commands"][0].update({"pass": index}), "pass or accesses")
        reject(graph, lambda g: g["commands"][0].update(accesses=[index]), "pass or accesses")
    for field, value in (("mode", False), ("mode", 0.0), ("usage", True), ("usage", 10.0)):
        reject(graph, lambda g: g["passes"][1]["accesses"][2].update({field: value}), "argument access")
    reject(graph, lambda g: g["commands"][2]["meshDraw"].update(argumentAccess=2.0), "argument access")
    reject(graph, lambda g: g["commands"][2]["meshDraw"].update(argumentAccess=1), "argument access")
    reject(graph, lambda g: g["commands"][2].update(accesses=[0, 1]), "argument access")
    reject(graph, lambda g: g["commands"][2]["meshDraw"].update(groups=[0, 0, 0]), "payload")
    reject(graph, lambda g: g["commands"][2]["meshDraw"].update(sizeBytes=8), "range")
    reject(graph, lambda g: g["commands"][2]["meshDraw"].update(offsetBytes=53), "range")
    reject(graph, lambda g: g["commands"][2]["meshDraw"]["viewport"].pop("width"), "viewport")
    reject(graph, lambda g: g["commands"][2]["meshDraw"]["scissor"].update(x=-1), "scissor")
    reject(graph, lambda g: None, "direct", read_direct_commands)
    require(raw == subprocess.check_output([sys.argv[1], "--graph-commands"]),
            "Graph projection changed after rejection")
    print("Viewer graph projection, legacy records, malformed inputs and recovery passed")


if __name__ == "__main__":
    main()
