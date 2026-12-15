"""Keep production and fixture list accesses on the same guarded, countable path."""

from pathlib import Path
import re


RENDER = Path(__file__).resolve().parents[2]
# No named SRV may escape this expression. An extra read through an alias could
# evade the per-index counter even when every returned item was correct.
LOAD = "OrigoBindless::ResolveStructuredBufferUniform<SceneAbi::WorkItem>(indices.items)[index]"
GUARD = "if(!InWorkPrefix(indices,index,effectiveCount)){return;}"
INDICES = "SceneAbi::ConsumeWorkIndicesindices,"


def normalize(source):
    code = re.sub(r"//[^\n]*|/\*.*?\*/", "", source, flags=re.DOTALL)
    return re.sub(r"\s+", "", code)


def check(code, fixture):
    accessor = "SceneAbi::WorkItemLoadWorkItem(" + INDICES + "uintindex){return" + LOAD + ";}"
    if code.count(".items") != 1 or accessor not in code:
        raise ValueError("WorkItem SRV must be indexed once at the recorded index")
    # One definition and one caller: the entry point or the fixture's counting wrapper.
    if code.count("LoadWorkItem(") != 2:
        raise ValueError("Unexpected access to the shared WorkItem loader")
    # Pin this small helper in full: matching the read and predicate separately
    # would allow a second assignment or early success to bypass the guard.
    prefix = ("boolInWorkPrefix(" + INDICES + "uintindex,outuinteffectiveCount){effectiveCount=0;"
              "if(index>=indices.capacity){returnfalse;}"
              "letbucket=OrigoBindless::ResolveStructuredBufferUniform"
              "<SceneAbi::WorkBucket>(indices.bucket);effectiveCount=bucket[0].effectiveCount;"
              "returneffectiveCount<=indices.capacity&&index<effectiveCount;}")
    if prefix not in code or code.count("InWorkPrefix(") != 2:
        raise ValueError("List access must reject a corrupt bucket and the entire suffix")
    main = code[code.index("voidconsumeWork("):]
    if "letindex=thread.x;uinteffectiveCount;" + GUARD not in main:
        raise ValueError("Missing effective-count guard for the dispatch index")
    load = "LoadTestItem(indices,index,item);" if fixture else "LoadWorkItem(indices,index);"
    if main.index(GUARD) > main.index(load):
        raise ValueError("WorkItem load precedes the effective-count guard")
    if not fixture:
        return

    start = code.index("uintLoadTestItem(")
    body = code[start:code.index("}", start)]
    if ("item=LoadWorkItem(indices,index);" not in body or
            "InterlockedAdd(loads[index].count,1,previous)" not in body):
        raise ValueError("WorkItem access and trace must use the same index")
    # Extra counted loads are allowed only for the two deliberate trace faults.
    calls = re.findall(r"LoadTestItem\(([^;]*)\);", main)
    expected = ["indices,index,item", "indices,effectiveCount,discarded", "indices,previous,discarded"]
    if code.count("LoadTestItem(") != 1 + len(expected) or calls != expected:
        raise ValueError("Unexpected list load in the fixture")


def check_consumer(common, fixture):
    directory = RENDER / "tests/shaders" if fixture else RENDER / "shaders"
    entry = normalize((directory / "ConsumeWork.slang").read_text(encoding="utf-8"))
    prefix = "../../shaders/" if fixture else ""
    include = f'#include"{prefix}ConsumeWork.slangh"'
    code = entry.replace(include, common)
    check(code, fixture)
    # Exercise both the shared accessor and the actual entry point, where a
    # second read could leave every result and every reported count unchanged.
    extra = LOAD.replace("[index]", "[min(index+1,indices.capacity-1)]")
    load = "LoadTestItem(indices,index,item);" if fixture else "LoadWorkItem(indices,index);"
    for changed in (
        code.replace(LOAD, extra),
        code.replace("return" + LOAD, "letnext=" + extra + ";return" + LOAD),
        code.replace("index<effectiveCount", "index<=effectiveCount"),
        code.replace("returneffectiveCount<=", "effectiveCount=indices.capacity;returneffectiveCount<="),
        code.replace("returneffectiveCount<=", "returntrue;returneffectiveCount<="),
        code.replace(GUARD, GUARD + "letnext=" + extra + ";"),
        code.replace(GUARD, GUARD + "letnext=LoadWorkItem(indices,index);"),
        code.replace(load, load + load),
    ):
        if changed == code:
            raise ValueError("Missing list-load mutation site")
        try:
            check(changed, fixture)
        except ValueError:
            continue
        raise ValueError("Uncounted list access escaped the source check")


def main():
    common = normalize((RENDER / "shaders/ConsumeWork.slangh").read_text(encoding="utf-8"))
    check_consumer(common, fixture=False)
    check_consumer(common, fixture=True)


if __name__ == "__main__":
    main()
