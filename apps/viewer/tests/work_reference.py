"""Independent checks shared by live Viewer diagnostics and the offline reader."""

import math


def require(condition, message):
    if not condition:
        raise ValueError(message)


ITEM_FIELDS = ("instanceSlot", "instanceGeneration", "geometryGeneration", "sectionIndex")
CHECK_FIELDS = ITEM_FIELDS + ("mapSlot", "geometrySlot", "materialSlot", "materialGeneration",
                              "firstTriangle", "triangleCount", "index0", "index1", "index2", "status")
POSITIONS = ("localPosition", "worldPosition")
ARRAYS = ("fixed", "list", "checks")
UNKNOWN_STATUS = 0xffffffff


def verify_projection(entry):
    width, height = entry["extent"]
    scale = 1 / math.tan(entry["verticalFovRadians"] / 2)
    view = entry["worldToView"]
    clip = entry["worldToClip"]
    require(len(view) == len(clip) == 16, "expected two 4x4 camera matrices")
    for i in range(0, 16, 4):
        x, y, z, w = view[i:i + 4]
        expected = (x * scale * height / width, y * scale, w * entry["nearPlaneMeters"], -z)
        require(all(math.isclose(a, b, rel_tol=2e-6, abs_tol=2e-6)
                    for a, b in zip(clip[i:i + 4], expected)), "work projection differs from the view")


def verify_details(data, maps, capacity, failures):
    fixed, items, checks = (data[name] for name in ARRAYS)
    require(len(fixed) == maps and len(items) == len(checks) == capacity,
            "incorrect Detailed array lengths")
    blocks = {}
    empty = dict.fromkeys(ITEM_FIELDS, 0)
    for index, item in enumerate(fixed):
        if item == empty:
            continue
        slot = item["instanceSlot"]
        block = blocks.setdefault(slot, [])
        require(item["instanceGeneration"] > 0 and item["geometryGeneration"] > 0
                and item["sectionIndex"] == len(block) and (not block or block[-1] == index - 1),
                f"invalid fixed section at map {index}")
        block.append(index)
    require(len(blocks) == data["passedInstances"]
            and sum(map(len, blocks.values())) == data["requestedCount"],
            "fixed work and append counts disagree")

    # Reservations can occur in any order. Only the final block may be partial.
    effective = data["effectiveCount"]
    remaining = set(blocks)
    previous_end = 0
    for index, (item, check) in enumerate(zip(items, checks)):
        require(all(type(check[field]) is int and 0 <= check[field] <= UNKNOWN_STATUS
                    for field in CHECK_FIELDS)
                and all(len(check[key]) == 4 and all(math.isfinite(v) for v in check[key])
                        for key in POSITIONS), f"invalid check[{index}] fields")
        if index >= effective:
            require(item == empty and not any(check[k] for k in CHECK_FIELDS)
                    and all(check[k] == [0] * 4 for k in POSITIONS), f"dirty work tail at {index}")
            continue
        slot, section = item["instanceSlot"], item["sectionIndex"]
        if section == 0:
            require(slot in remaining and previous_end == index,
                    f"repeated or interleaved block at list[{index}]")
            remaining.remove(slot)
            previous_end = index + len(blocks[slot])
        else:
            require(index and items[index - 1]["instanceSlot"] == slot
                    and items[index - 1]["sectionIndex"] + 1 == section,
                    f"missing or out-of-order section at list[{index}]")
        require(0 <= section < len(blocks[slot]), f"invalid section at list[{index}]")
        map_slot = blocks[slot][section]
        status = failures.get((slot, section), 1)
        require(item == fixed[map_slot] and all(check[k] == item[k] for k in ITEM_FIELDS)
                and check["status"] == status, f"unexpected item or status at check[{index}]: {check}")
        if status in (1, UNKNOWN_STATUS):
            require(check["mapSlot"] == map_slot and check["materialGeneration"] > 0
                    and check["triangleCount"] > 0 and all(check[k][3] == 1 for k in POSITIONS),
                    f"incomplete consumption at check[{index}]")
    require(not remaining or data["overflow"], "untruncated work omitted a passed instance")
