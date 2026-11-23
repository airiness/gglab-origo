"""Validate the D3D12 and DXGI InfoQueue records emitted on teardown."""

import re


D3D12_VALIDATION = "debug-layer"
D3D12_DEBUG_ENV = "ORIGO_D3D12_DEBUG_LAYER"
_PREFIX = "ORIGO_D3D12_VALIDATION "


def d3d12_evidence(text):
    counts = {"probe": [], "device": [], "dxgi": []}
    allowed_warnings = []
    errors = []
    for line in text.splitlines():
        if not line.startswith(_PREFIX):
            continue
        diagnostic = line[len(_PREFIX):].rstrip()
        checked = re.fullmatch(r"(probe|device|dxgi) checked ([0-9]+)", diagnostic)
        if checked:
            counts[checked[1]].append(int(checked[2]))
        elif re.match(r"device allowed warning 820 ", diagnostic):
            allowed_warnings.append(820)
        else:
            errors.append(diagnostic)
    if not counts["probe"] or len(counts["device"]) != 1 or len(counts["dxgi"]) != 1:
        errors.append("Expected Debug Layer evidence from probe, device and DXGI InfoQueues")
    if errors:
        return {"mode": D3D12_VALIDATION, "status": "failed", "error": "; ".join(errors)}
    return {"mode": D3D12_VALIDATION, "status": "passed", "observedMessageCounts": counts,
            "allowedWarnings": allowed_warnings}
