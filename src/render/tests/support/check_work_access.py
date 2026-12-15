"""Keep every logical list access in the counted consumer accessor."""

from pathlib import Path
import re


RENDER = Path(__file__).resolve().parents[2]
# No named SRV may escape this expression. An additional read through an alias
# would evade the per-index counter even when every returned item was correct.
LOAD = "OrigoBindless::ResolveStructuredBufferUniform<SceneAbi::WorkItem>(indices.items)[index]"


def normalize(source):
    code = re.sub(r"//[^\n]*|/\*.*?\*/", "", source, flags=re.DOTALL)
    return re.sub(r"\s+", "", code)


def check(code):
    # Keep the handle local. Reading through a named SRV, another resolver or a
    # second field access would make the counter insufficient as an oracle.
    if code.count(".items") != 1 or code.count(LOAD) != 1:
        raise ValueError("WorkItem SRV must be indexed once at the recorded index")
    start = code.index("uintLoadWorkItem(")
    end = code.index("}", start)
    body = code[start:end]
    if "item=" + LOAD + ";" not in body or "InterlockedAdd(loads[index].count,1,previous)" not in body:
        raise ValueError("WorkItem access and trace must use the same index")
    if "returneffectiveCount<=indices.capacity&&index<effectiveCount;" not in code:
        raise ValueError("List access must reject a corrupt bucket and the entire suffix")
    main = code[code.index("voidconsumeWork("):]
    guard = "if(!InWorkPrefix(index,effectiveCount)){return;}"
    if main.index(guard) > main.index("LoadWorkItem("):
        raise ValueError("WorkItem load precedes the effective-count guard")
    # Extra loads are allowed only for the two deliberate trace faults.
    calls = re.findall(r"LoadWorkItem\(([^;]*)\);", main)
    if calls != ["index,item", "effectiveCount,discarded", "previous,discarded"]:
        raise ValueError("Unexpected list load in the consumer")


def main():
    entry = (RENDER / "tests/shaders/ConsumeWork.slang").read_text(encoding="utf-8")
    common = (RENDER / "shaders/ConsumeWork.slangh").read_text(encoding="utf-8")
    code = normalize(common + "\n" + entry)
    check(code)
    # An extra read can leave every result and every reported count unchanged.
    extra = LOAD.replace("[index]", "[min(index+1,indices.capacity-1)]")
    for changed in (
        code.replace(LOAD, extra),
        code.replace("item=" + LOAD, "letnext=" + extra + ";item=" + LOAD),
        code.replace("index<effectiveCount", "index<=effectiveCount"),
        code.replace("LoadWorkItem(index,item);", "LoadWorkItem(index,item);LoadWorkItem(index,item);"),
    ):
        if changed == code:
            raise ValueError("Missing list-load mutation site")
        try:
            check(changed)
        except ValueError:
            continue
        raise ValueError("Uncounted list access escaped the source check")


if __name__ == "__main__":
    main()
