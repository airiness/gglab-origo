"""Balanced, independent process pairs. Reject incomplete blocks and changed work."""

import math
import random
import statistics


def order(block):
    return "BAAB" if block % 2 else "ABBA"


def compare(rows, metric, blocks):
    if blocks < 2 or len(rows) != 4 * blocks:
        raise ValueError("Incomplete comparison")
    pairs = []
    for i in range(blocks):
        members = rows[4*i:4*i+4]
        if "".join(r["side"] for r in members) != order(i) or any(
                r["index"] != 4*i+j or r["workload"] != rows[0]["workload"]
                for j, r in enumerate(members)):
            raise ValueError(f"Order or coverage changed in block {i}")
        for x, y in (members[:2], members[2:]):
            a, b = (x, y) if x["side"] == "A" else (y, x)
            left, right = a[metric], b[metric]
            if not all(math.isfinite(v) and v > 0 for v in (left, right)):
                raise ValueError(f"Invalid {metric}")
            pairs.append((x["side"] + y["side"], right-left, 100*(right-left)/left))
    # Both directions in a block stay together. Frames are never independent trials.
    rng = random.Random(41791)
    estimates = [[], []]
    for _ in range(10000):
        sample = [pair for _ in range(blocks) for j in (2*rng.randrange(blocks),)
                  for pair in pairs[j:j+2]]
        for k, values in enumerate(estimates):
            values.append(statistics.median(p[k+1] for p in sample))
    result = {"pairs": pairs}
    for k, key in enumerate(("delta", "percent")):
        values = sorted(estimates[k])
        result[key] = {direction: statistics.median(p[k+1] for p in pairs
                                                    if direction in ("all", p[0]))
                       for direction in ("AB", "BA", "all")}
        result[key].update(absMedian=statistics.median(abs(p[k+1]) for p in pairs),
                           ci95=[values[249], values[9749]])
    for side in "AB":
        values = sorted(r[metric] for r in rows if r["side"] == side)
        result[side] = dict(n=len(values), median=statistics.median(values),
                            p95=values[math.ceil(.95*len(values))-1], maximum=values[-1])
    return result
