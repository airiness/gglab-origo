"""Validate the D3D12 and DXGI InfoQueue records emitted on teardown."""

import re


D3D12_VALIDATION = "debug-layer"
D3D12_DEBUG_ENV = "ORIGO_D3D12_DEBUG_LAYER"
D3D12_PREFIX = "ORIGO_D3D12_VALIDATION "
# The clear recipe clears one texture to two colors without an optimized clear value.
CLEAR_VALUE_WARNING = 820


def d3d12_evidence(text, *, instances=1, allowed_warnings=(CLEAR_VALUE_WARNING,)):
    """Each Instance reports one DXGI queue and the process's single device reports its own."""
    counts = {"probe": [], "device": [], "dxgi": []}
    allowed = []
    errors = []
    for line in text.splitlines():
        if not line.startswith(D3D12_PREFIX):
            continue
        diagnostic = line[len(D3D12_PREFIX):].rstrip()
        checked = re.fullmatch(r"(probe|device|dxgi) checked ([0-9]+)", diagnostic)
        warning = re.match(r"device allowed warning ([0-9]+) ", diagnostic)
        if checked:
            counts[checked[1]].append(int(checked[2]))
        elif warning and int(warning[1]) in allowed_warnings:
            allowed.append(int(warning[1]))
        else:
            errors.append(diagnostic)
    if not counts["probe"] or len(counts["device"]) != 1 or len(counts["dxgi"]) != instances:
        errors.append("Expected Debug Layer evidence from probe, device and DXGI InfoQueues")
    if errors:
        return {"mode": D3D12_VALIDATION, "status": "failed", "error": "; ".join(errors)}
    return {"mode": D3D12_VALIDATION, "status": "passed", "observedMessageCounts": counts,
            "allowedWarnings": allowed}
