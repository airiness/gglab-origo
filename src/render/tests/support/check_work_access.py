"""Source regression guard for the two consumers, not a proof about compiled memory traffic."""

from pathlib import Path
import re


RENDER = Path(__file__).resolve().parents[2]
TRACE = "#if defined(ORIGO_TRACE_WORK_LOADS)"
LOAD = "OrigoBindless::ResolveStructuredBufferUniform<SceneAbi::WorkItem>(indices.items)[index]"
BOUND = "if (effectiveCount > indices.capacity || index >= effectiveCount) { return false; }"
LOADER = f"""
bool TryLoadWorkItem(SceneAbi::ConsumeWorkIndices indices, uint index,
                     out uint effectiveCount, out SceneAbi::WorkItem item)
{{
    item = (SceneAbi::WorkItem)0;
    effectiveCount = 0;
    if (index >= indices.capacity) {{ return false; }}
    let bucket = OrigoBindless::ResolveStructuredBufferUniform<SceneAbi::WorkBucket>(indices.bucket);
    effectiveCount = bucket[0].effectiveCount;
    {BOUND}
    item = {LOAD};
    return true;
}}
"""
INJECT = f"""
void InjectLoad(SceneAbi::ConsumeWorkIndices indices, uint index)
{{
    let item = {LOAD};
    RecordLoad(index, item);
}}
"""
SELECT = f"""
{TRACE}
    let indices = trace.base;
#else
    SceneAbi::ConsumeWorkIndices indices = bindings;
#endif
"""
EXTRA = f"""
{TRACE}
    if (trace.fault == SceneTestAbi::kFaultExtraLoad && index == effectiveCount &&
        index < indices.capacity)
    {{
        InjectLoad(indices, index);
    }}
#endif
"""
RECORD = f"""
{TRACE}
    let previous = RecordLoad(index, item);
    let fault = trace.fault;
    if (fault == SceneTestAbi::kFaultDuplicateLoad && index == 0 && previous < effectiveCount)
    {{
        InjectLoad(indices, previous);
    }}
#endif
"""
CALL = "if (!TryLoadWorkItem(indices, index, effectiveCount, item))"
COUNT = "InterlockedAdd(loads[index].count, 1, previous);"
TRACE_START = f"""
uint RecordLoad(uint index, SceneAbi::WorkItem item)
{{
    let loads = OrigoBindless::ResolveStructuredUavUniform<SceneTestAbi::WorkLoad>(trace.loads);
    uint previous;
    {COUNT}
"""


def tokens(source):
    code = re.sub(r"//[^\n]*|/\*.*?\*/", " ", source, flags=re.DOTALL)
    code = re.sub(r"\bconst\s+uint\s+(\w+)\s*=", r"let \1 =", code)
    return " ".join(re.findall(r"\w+|[^\s\w]", code))


def check(common, entry, fixture):
    # Match complete straight-line regions including their enclosing braces. Finding a
    # predicate somewhere before a load would allow an enclosing branch to bypass it.
    if common.count(tokens(LOADER)) != 1 or common.count(". items") != 1:
        raise ValueError("Changed guarded loader or extra shared list access")
    start = f"""
    void consumeWork(uint3 thread: SV_DispatchThreadID)
    {{
        {SELECT if fixture else ""}
        let index = thread.x;
        uint effectiveCount;
        SceneAbi::WorkItem item;
        {CALL}
        {{
            {EXTRA if fixture else ""}
            return;
        }}
        {RECORD if fixture else ""}
    """
    if entry.count(tokens(start)) != 1 or entry.count("consumeWork (") != 1:
        raise ValueError("Entry must use the dispatch index and reject a failed load")
    if (common + entry).count("TryLoadWorkItem (") != 2 or entry.count(". items") != int(fixture):
        raise ValueError("Unexpected list access")
    if fixture and (tokens(INJECT) not in entry or entry.count("InjectLoad (") != 3 or
                    entry.count("RecordLoad (") != 3 or
                    tokens(TRACE_START) not in entry):
        raise ValueError("Unexpected fault injection or load trace")


def check_consumer(common, fixture):
    directory = RENDER / "tests/shaders" if fixture else RENDER / "shaders"
    entry = (directory / "ConsumeWork.slang").read_text(encoding="utf-8")
    prefix = "../../shaders/" if fixture else ""
    if tokens(entry).count(tokens(f'#include "{prefix}ConsumeWork.slangh"')) != 1:
        raise ValueError("Missing shared access path")
    check(tokens(common), tokens(entry), fixture)
    check(tokens(common), tokens(entry.replace("let index", "const uint index")), fixture)

    def reject(source, site, replacement):
        original = tokens(source)
        if original.count(tokens(site)) != 1:
            raise ValueError(f"Expected a unique mutation site: {site}")
        changed = original.replace(tokens(site), tokens(replacement))
        try:
            if source is common:
                check(changed, tokens(entry), fixture)
            else:
                check(tokens(common), changed, fixture)
        except ValueError:
            return
        raise ValueError(f"List access mutation escaped the source check: {replacement}")

    reject(common, BOUND, "if (index != 0) {" + BOUND + "}")
    reject(common, "index >= indices.capacity", "index > indices.capacity")
    reject(common, BOUND, BOUND.replace("index >=", "index >"))
    reject(common, BOUND, "effectiveCount = indices.capacity;" + BOUND)
    reject(common, BOUND, "return true;" + BOUND)
    reject(common, LOAD, LOAD.replace("[index]", "[index + 1]"))
    reject(common, "item = " + LOAD, f"let extra = {LOAD}; item = {LOAD}")
    reject(entry, CALL, "if (thread.x != 0) " + CALL)
    reject(entry, CALL, f"let extra = {LOAD}; " + CALL)
    reject(entry, CALL, "TryLoadWorkItem(indices, index, effectiveCount, item);" + CALL)
    if fixture:
        reject(entry, COUNT, "if (index != 0) " + COUNT)
        reject(entry, EXTRA, "InjectLoad(indices, index);")
        reject(entry, "RecordLoad(index, item); }", "RecordLoad(0, item); }")


if __name__ == "__main__":
    shared = (RENDER / "shaders/ConsumeWork.slangh").read_text(encoding="utf-8")
    check_consumer(shared, fixture=False)
    check_consumer(shared, fixture=True)
