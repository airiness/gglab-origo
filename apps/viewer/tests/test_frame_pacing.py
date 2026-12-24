"""Exercise the uninterrupted pacing baseline without launching a Viewer."""

import unittest

import run_frame_pacing as pacing
from capture_pairs import compare


def history():
    device = dict(event="device", backend="vulkan", adapter={"uuid": "test"})
    surface = dict(device, event="window-conditions", generation=1, extent=[1000, 780],
                   framePacing="uncapped", targetHz=None, vsyncRequested="off", presentMode="immediate")
    count = pacing.STILL + pacing.MEMBERS
    records = [device, surface]
    for i in range(count):
        # Other queue work can leave gaps between successful submissions.
        scene, output = 4 * i + 1, 4 * i + 3
        records.extend((
            dict(event="window-publication", scene=1, sequence=i + 1, point=scene, revision=1, colorRevision=i + 1,
                 preset="First World courtyard", extent=surface["extent"], worldToView=[], verticalFovRadians=1,
                 nearPlaneMeters=.1, clearColor=[], directionalLight=True, light={}, animationPhaseSeconds=0,
                 rasterDraws=25, triangles=4250, animationPlaying=False, geometryWorkStatus="None"),
            dict(event="window-output", generation=1, extent=surface["extent"], scene=1, sceneSubmissionSequence=i + 1,
                 sceneSubmissionPoint=scene, outputSubmissionPoint=output, sceneRevision=1, colorRevision=i + 1,
                 presentExport=True, status="presented"),
            dict(event="window-profile", sequence=i + 1, operation=i + 1, run=1, configuration=1, pending=False,
                 scenePoint=scene, producerPoint=scene, outputPoint=output, colorRevision=i + 1,
                 extent=surface["extent"], worldToView=[], fov=1, scopes=1, counters=1, sceneTimed=False,
                 outputTimed=False, hostStartNs=i * 1000, hostIntervalNs=1000 if i else None, frameNotReady=0,
                 frameChecks=int(i >= 2), frameCheckNs=0, presentRetries=0, presentRetryNs=0,
                 eventWaits=0, eventWaitNs=0, pollCalls=1, pollNs=0),
        ))
    records.append(dict(event="profile-settlement", run=1, retained=count, pending=0, rejected=0))
    return records


class CapturePairTests(unittest.TestCase):
    def setUp(self):
        self.rows = [
            {"index": i, "side": side, "workload": {"frames": 900, "observed": 900},
             "ns": 100 if side == "A" else 110}
            for i, side in enumerate("ABBABAAB")
        ]

    def test_balanced_blocks(self):
        result = compare(self.rows, "ns", 2)
        self.assertEqual(result["percent"]["ci95"], [10, 10])
        self.assertEqual(result["delta"]["AB"], 10)
        self.assertEqual(result["delta"]["BA"], 10)
        self.assertEqual(result["A"]["n"], 4)
        # Opposite order effects within each block cancel. Resampling
        # individual pairs would give a non-zero confidence interval.
        for row, value in zip(self.rows, (100, 120, 80, 100, 80, 100, 100, 120)):
            row["ns"] = value
        result = compare(self.rows, "ns", 2)
        self.assertEqual(result["percent"]["ci95"], [0, 0])
        self.assertEqual(result["percent"]["AB"], 20)
        self.assertEqual(result["percent"]["BA"], -20)

    def test_reject_changed_members_or_work(self):
        with self.assertRaises(ValueError):
            compare(self.rows[:-1], "ns", 2)
        for changed in (dict(side="A"), dict(index=0), dict(ns=0), dict(ns=float("nan")),
                        dict(workload={"frames": 900, "observed": 899})):
            with self.subTest(changed=changed), self.assertRaises(ValueError):
                compare(self.rows[:-1] + [dict(self.rows[-1], **changed)], "ns", 2)


class FramePacingTests(unittest.TestCase):
    def test_complete_samples(self):
        result = pacing.check(history(), "uncapped", "off")
        for name in ("before", "moving", "after"):
            sample = result[name]
            self.assertEqual((sample["count"], sample["scenes"], sample["outputs"]), (120, 120, 120))

    def test_consistently_wrong_points_are_not_submission_evidence(self):
        records = history()
        scenes = [r for r in records if r["event"] == "window-publication"]
        outputs = [r for r in records if r["event"] == "window-output"]
        rows = [r for r in records if r["event"] == "window-profile"]

        def set_points(i, scene, output):
            scenes[i]["point"] = outputs[i]["sceneSubmissionPoint"] = scene
            rows[i]["scenePoint"] = rows[i]["producerPoint"] = scene
            rows[i]["outputPoint"] = outputs[i]["outputSubmissionPoint"] = output

        for i in (pacing.WARMUP, pacing.MOVING, pacing.STILL):
            previous = rows[i - 1]["outputPoint"]
            scene, output = rows[i]["scenePoint"], rows[i]["outputPoint"]
            for bad_scene, bad_output in ((scene, 0), (scene, previous), (scene, scene), (scene, scene - 1),
                                          (0, output), (previous, output), (scene, 2**64), (scene, float(output))):
                set_points(i, bad_scene, bad_output)
                with self.subTest(i=i, scene=bad_scene, output=bad_output), self.assertRaises(ValueError):
                    pacing.check(records, "uncapped", "off")
            set_points(i, scene, output)


if __name__ == "__main__":
    unittest.main()
