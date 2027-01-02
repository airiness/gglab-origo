"""Check Detailed work blocks in the installed reader with two synthetic instances."""

from pathlib import Path
import sys
import unittest


def blocks(count, order):
    fixed = [dict(instanceSlot=i // 6, instanceGeneration=1, geometryGeneration=1, sectionIndex=i % 6)
             for i in range(6 * count)]
    checks = []
    for i in order:
        check = dict.fromkeys(CHECK_FIELDS, 0)
        check.update(fixed[i], mapSlot=i, materialGeneration=1, triangleCount=1, status=1,
                     localPosition=[0, 0, 0, 1], worldPosition=[0, 0, 0, 1])
        checks.append(check)
    return dict(fixed=fixed, list=[fixed[i].copy() for i in order], checks=checks,
                requestedCount=len(fixed), effectiveCount=len(order), passedInstances=count,
                overflow=int(len(order) < len(fixed)))


class Work(unittest.TestCase):
    def test_prefix(self):
        a, b = list(range(6)), list(range(6, 12))
        for first, second in ((a, b), (b, a)):
            verify_details(blocks(2, first + second[:2]), 12, 8, {})
            with self.assertRaises(ValueError):
                verify_details(blocks(2, first[:4] + second[:4]), 12, 8, {})

    def test_tail(self):
        data = blocks(1, range(6))
        data["fixed"].append(dict.fromkeys(ITEM_FIELDS, 0))
        data["list"].append(dict.fromkeys(ITEM_FIELDS, 0))
        data["checks"].append(dict(dict.fromkeys(CHECK_FIELDS, 0), localPosition=[0]*4,
                                   worldPosition=[0]*4))
        verify_details(data, 7, 7, {})
        data["list"][-1]["sectionIndex"] = 2
        with self.assertRaises(ValueError):
            verify_details(data, 7, 7, {})


if __name__ == "__main__":
    sys.path.insert(0, str(Path(sys.argv.pop()).resolve()))
    from work_reference import CHECK_FIELDS, ITEM_FIELDS, verify_details
    unittest.main()
