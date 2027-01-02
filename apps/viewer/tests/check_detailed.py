"""CPU controls for identity, order, truncation and producer failures."""

import copy
import hashlib
import json
import math
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parent))
if __name__ == "__main__":
    TOOL, TESTS, BUNDLE = [Path(arg).resolve() for arg in sys.argv[1:]]
    sys.path.insert(1, str(BUNDLE))
from work_reference import CHECK_FIELDS, ITEM_FIELDS, verify_details
from courtyard_reference import FIXED, INSTANCES, SECTIONS, world_position


def consumption(index):
    item = FIXED[index]
    slot, section = item["instanceSlot"], item["sectionIndex"]
    geometry, materials = INSTANCES[slot][:2]
    first, count, (a, b, c), local = SECTIONS[geometry][section]
    return dict(item, mapSlot=index, geometrySlot=geometry, materialSlot=materials[section],
                materialGeneration=1, firstTriangle=first, triangleCount=count, index0=a,
                index1=b, index2=c, status=1, localPosition=[*local, 1],
                worldPosition=world_position(slot, local, 0, None))


def delivery(order):
    # The two cubes each have six sections. Either may reserve the first block.
    limit = len(order)
    receipt = dict(scene=2**64-1, revision=2, sequence=2**53+1, queue="graphics", point=19,
                   outputSubmissionPoint=20, colorRevision=3, inspection="Detailed", frustumCulling=True,
                   extent=[960, 720], verticalFovRadians=math.pi/2, nearPlaneMeters=0.1,
                   worldToView=[1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1],
                   clearColor=[0, 0, 0, 1], directionalLight=True,
                   light=dict(towardLight=[0, 1, 0], intensity=1, ambient=0))
    work = dict(receipt, event="geometry-work", materialMapCapacity=25, capacity=limit,
                worldToClip=[0.75, 0, 0, 0, 0, 1, 0, 0, 0, 0, 0, -1, 0, 0, 0.1, 0],
                observedSequence=receipt["sequence"], testedInstances=9, passedInstances=9,
                requestedCount=25, effectiveCount=limit, droppedCount=25-limit,
                invalidWorkItems=0, invalidInputs=0, numericFallbacks=0, overflow=int(limit < 25),
                fixed=copy.deepcopy(FIXED), list=[FIXED[i].copy() for i in order],
                checks=[consumption(i) for i in order])
    receipt.update(geometryWorkStatus="Submitted", requestedCapacity=limit)
    device = dict(event="device", adapter=dict(name="CPU control"), backend="vulkan",
                  binding="VulkanMutableV1")
    return dict(schema="origo.viewer.detailed/1", device=device, shot="overview",
                receipt=receipt, work=work)


def rejected(doc):
    work = doc["work"]
    work["evidence"] = {k: work.pop(k) for k in (
        "fixed", "list", "checks", "observedSequence", "testedInstances", "passedInstances",
        "requestedCount", "effectiveCount", "droppedCount", "invalidWorkItems", "invalidInputs",
        "numericFallbacks", "overflow")}
    work.update(error="invalid section", failure=dict(resource="checks", field="status",
                                                      actual=6, expected=1, itemIndex=0))
    work["evidence"]["checks"][0]["status"] = 6
    work["evidence"]["invalidWorkItems"] = 1
    return doc


A, B = list(range(8, 14)), list(range(18, 24))


class Detailed(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.root = Path(temp.name)
        self.reader = shutil.copyfile(BUNDLE, self.root / "reader.pyz")
        self.source = self.root / "delivery.json"
        self.count = 0

    def invoke(self, *cmd, status=0):
        result = subprocess.run(cmd, capture_output=True, cwd=self.root, timeout=15)
        self.assertEqual(result.returncode, status, (cmd, result.stdout, result.stderr))
        self.assertNotIn(b"Traceback", result.stderr)
        if status == 1:
            self.assertTrue(result.stderr and not result.stdout)
        return result.stdout

    def pack(self, doc, status=0):
        self.count += 1
        dest = self.root / str(self.count)
        self.source.write_bytes(json.dumps(doc).encode())
        self.invoke(TOOL, "pack-detailed", self.source, dest, status=status)
        if status:
            self.assertFalse((dest / "manifest.json").exists())
        else:
            self.assertEqual((dest / "detailed.json").read_bytes(), self.source.read_bytes())
        return dest

    def read(self, dest, status=0):
        self.invoke(TOOL, "inspect", dest, status=int(status == 1))
        result = self.invoke(sys.executable, "-I", "-B", "-S", self.reader, dest, status=status)
        if status != 1:
            return json.loads(result)

    def test_handoff(self):
        for order in (A+B[:2], B+A[:2], [], list(range(25))):
            doc = delivery(order)
            dest = self.pack(doc)
            if order == A+B[:2]:
                self.invoke(TESTS, "--detailed", self.source, self.root)
            self.source.unlink()
            result = self.read(dest.rename(self.root / ("moved " + dest.name)))
            self.assertEqual(result["effectiveCount"], len(order))
            self.assertEqual(result["droppedCount"], 25-len(order))
            self.assertEqual(result["sequence"], str(2**53+1))
            self.assertEqual(result["scene"], str(2**64-1))

    def test_blocks_and_consumption(self):
        # Keep the same count and align the consumer with every wrong item.
        for order in (A[:4]+B[:4], A+A[:2], A+B[1:3], A[:3]+A[2:5]+B[:2]):
            self.assertIn("contentError", self.read(self.pack(delivery(order)), 3))
        for key in CHECK_FIELDS:
            doc = delivery(A+B[:2])
            doc["work"]["checks"][3][key] += 1
            self.assertIn("contentError", self.read(self.pack(doc), 3))
        doc = delivery(A+B[:2])
        doc["work"]["fixed"][24]["geometryGeneration"] += 1
        self.read(self.pack(doc), 3)
        doc = delivery(A+B[:2])
        doc["work"]["checks"][0]["worldPosition"] = [0, 0, 0, 1]
        self.read(self.pack(doc), 3)

    def test_two_instance_reference(self):
        # M=12 control exercises the exact same prefix rules without a courtyard.
        for first, second in ((A, B), (B, A)):
            for n in (6, 4):
                order = first[:n] + second[:8-n]
                data = delivery(order)["work"]
                data.update(fixed=[FIXED[i] for i in A+B], passedInstances=2, requestedCount=12,
                            droppedCount=4)
                for check in data["checks"]:
                    check["mapSlot"] = (A+B).index(check["mapSlot"])
                if n == 6:
                    verify_details(data, 12, 8, {})
                else:
                    with self.assertRaises(ValueError):
                        verify_details(data, 12, 8, {})
        # Capacity beyond the effective prefix must be initialized.
        data = delivery(A)["work"]
        data.update(fixed=[FIXED[i] for i in A], passedInstances=1, requestedCount=6,
                    droppedCount=0, overflow=0)
        for i, check in enumerate(data["checks"]):
            check["mapSlot"] = i
        data["fixed"].append(dict.fromkeys(ITEM_FIELDS, 0))
        data["list"].append(dict.fromkeys(ITEM_FIELDS, 0))
        data["checks"].append(dict(dict.fromkeys(CHECK_FIELDS, 0), localPosition=[0]*4,
                                   worldPosition=[0]*4))
        verify_details(data, 7, 7, {})
        data["list"][-1]["sectionIndex"] = 2
        with self.assertRaises(ValueError):
            verify_details(data, 7, 7, {})

    def test_untrusted(self):
        for key, value in (("observedSequence", 2), ("sequence", 2), ("point", 20),
                           ("colorRevision", 4), ("scene", 17), ("revision", 3),
                           ("outputSubmissionPoint", 22), ("queue", "transfer"),
                           ("frustumCulling", False), ("inspection", "Statistics"),
                           ("materialMapCapacity", 26), ("capacity", 9), ("effectiveCount", 7),
                           ("invalidWorkItems", 9), ("fixed", []), ("list", []), ("checks", []),
                           ("extent", [100, 300]), ("droppedCount", 17.0)):
            doc = delivery(A+B[:2])
            doc["work"][key] = value
            self.pack(doc, 1)
        for status in ("None", "BudgetFull"):
            doc = delivery(A+B[:2])
            doc["receipt"]["geometryWorkStatus"] = status
            self.pack(doc, 1)
        doc = delivery(A+B[:2])
        doc["work"]["checks"][0]["status"] = True
        self.pack(doc, 1)
        doc = delivery(A+B[:2])
        doc["receipt"]["requestedCapacity"] = None
        self.pack(doc, 1)
        doc = delivery(A+B[:2])
        doc["work"]["checks"][0]["worldPosition"] = [0, {"fp32Bits": 0x7fc00000}, 0, 1]
        self.read(self.pack(doc), 3)
        doc["work"]["checks"][0]["worldPosition"][1] = None
        self.pack(doc, 1)

    def test_producer_error(self):
        doc = rejected(delivery(A+B[:2]))
        answer = self.read(self.pack(doc), 3)
        self.assertTrue(answer["producerRejected"] and not answer["success"])
        self.assertEqual(answer["failure"], doc["work"]["failure"])
        doc["work"]["failure"]["field"] = "sequence"
        self.pack(doc, 1)
        doc["work"]["failure"]["field"] = "status"
        evidence = doc["work"]["evidence"]
        evidence["observedSequence"] += 1
        self.pack(doc, 1)
        evidence["observedSequence"] -= 1
        evidence["checks"].pop()
        self.pack(doc, 1)
        del doc["work"]["evidence"]
        self.pack(doc, 1)

    def test_rehashed(self):
        package = self.pack(delivery(A+B[:2]))
        manifest = package / "manifest.json"
        payload = package / "detailed.json"
        entry = json.loads(manifest.read_bytes())
        doc = json.loads(payload.read_bytes())
        doc["work"]["observedSequence"] += 1
        raw = json.dumps(doc).encode()
        payload.write_bytes(raw)
        entry["run"]["id"] = hashlib.sha256(raw).hexdigest()
        entry["artifacts"][0].update(bytes=str(len(raw)), sha256=entry["run"]["id"])
        manifest.write_bytes(json.dumps(entry).encode())
        self.read(package, 1)
        package = self.pack(delivery(A+B[:2]))
        manifest = package / "manifest.json"
        entry = json.loads(manifest.read_bytes())
        entry["evidence"][0]["sequence"] = "1"
        manifest.write_bytes(json.dumps(entry).encode())
        self.read(package, 1)


if __name__ == "__main__":
    unittest.main(argv=[sys.argv[0]])
