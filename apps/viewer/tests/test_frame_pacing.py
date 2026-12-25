"""Exercise the uninterrupted pacing baseline without launching a Viewer."""

import unittest

import run_frame_pacing as pacing
from run_capture_costs import scene_result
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

    def test_scene_cost_requires_actual_adapter_coverage_and_commands(self):
        adapter = "luid:0100000000000000"
        device = ('ORIGO_VIEWER {"event":"device","backend":"vulkan",'
                  '"adapter":{"luid":"' + adapter + '"}}\n')
        once = device + "Scene cost 900 10 900 920 900 2 7 43 4 20 300"
        self.assertEqual(scene_result(once, "vulkan", adapter, "once", True)["metricNs"], 1)
        for bad in (once.replace(adapter, "luid:0000000000000000"), once.replace("920 900", "920 899"),
                    once.replace("2 7", "0 7"), once.replace("43 4", "43 2"),
                    once.replace("10 900", "901 900"), once + "\n" + once):
            with self.subTest(bad=bad), self.assertRaises(ValueError):
                scene_result(bad, "vulkan", adapter, "once", True)
        with self.assertRaises(ValueError):
            scene_result(once, "vulkan", adapter, "once", False)
        with self.assertRaises(ValueError):
            scene_result(once, "vulkan", adapter, "copy", True)


    def test_scene_barriers_follow_the_previous_physical_use(self):
        adapter = "luid:0100000000000000"
        device = ('ORIGO_VIEWER {"event":"device","backend":"d3d12",'
                  '"adapter":{"luid":"' + adapter + '"}}')
        # Stable, independently specified courtyard recordings. Allocation 8 first
        # appears after warm-up. Diagnostics and bucket subsequently trade buffers.
        warm = ("|Fixed geometry work:2:2:|Compact work:3:3:|Work counts:4:3:"
                "|Work diagnostics:5:3:|Work bucket:6:2:|Work checks:7:2:")
        reused = ("|Fixed geometry work:2:4:CW|Compact work:3:6:RCW|Work counts:4:6:RCW"
                  "|Work diagnostics:5:5:CW|Work bucket:6:5:RCW|Work checks:7:4:CW")
        late = reused.replace("3:6:RCW", "8:3:")
        swap = reused.replace("5:5:CW", "6:6:RCW").replace("6:5:RCW", "5:4:CW")
        restored = reused.replace("5:5:CW", "5:6:RCW").replace("6:5:RCW", "6:4:CW")
        rows = [device, f"Scene barriers 1 34 0{warm}"]
        rows.extend(f"Scene barriers {i} 39 0{reused}" for i in range(2, 121))
        rows.extend([f"Scene barriers 121 36 0{late}", f"Scene barriers 122 39 0{swap}",
                     f"Scene barriers 123 39 0{restored}"])
        rows.extend(f"Scene barriers {i} 39 0{reused}" for i in range(124, 1021))
        rows.append("Scene cost 900 10 900 920 900 0 6300 35097 0 18000 300")

        def check(lines, mode="graph"):
            return scene_result("\n".join(lines), "d3d12", adapter, mode, True)

        self.assertEqual(check(rows)["counts"][1], 35097)
        copies = [line.replace(" 0|", " 4|").replace("4:3:", "4:7:").replace("4:6:", "4:10:")
                  for line in rows]
        for i in range(1, 1021):
            fields = copies[i].split(" ", 4)
            fields[3] = str(int(fields[3]) + 4)
            copies[i] = " ".join(fields)
        copies[-1] = "Scene cost 900 10 900 920 900 1800 6300 38697 3600 18000 300"
        self.assertEqual(check(copies, "copy")["counts"][1], 38697)
        for i, old, new in (
                (121, "2:4:CW", "2:3:C"),             # missing reuse dependency
                (121, "8:3:", "8:3:W"),               # fabricated predecessor
                (122, "6:6:RCW", "6:6:CCW"),          # same count, wrong source
                (122, "6:6:RCW", "5:6:RCW"),          # duplicate allocation
                (123, restored, reused),               # same total, wrong previous role
                (120, "120 39", "119 39"),             # broken warm-up
                (-1, "35097", "35100")):
            bad = rows.copy()
            bad[i] = bad[i].replace(old, new)
            with self.subTest(row=i, change=old), self.assertRaises(ValueError):
                check(bad)
        with self.assertRaises(ValueError):
            check([device, rows[-1].replace("35097", "35100")])
        with self.assertRaises(ValueError):
            check(copies[:121] + [rows[121]] + copies[122:], "copy")


class FramePacingTests(unittest.TestCase):
    def test_complete_samples(self):
        result = pacing.check(history(), "uncapped", "off")
        self.assertEqual(result["sample"]["count"], 360)
        for name in ("before", "moving", "after"):
            sample = result[name]
            self.assertEqual((sample["count"], sample["scenes"], sample["outputs"]), (120, 120, 120))

    def test_combined_window_tail_excludes_guards(self):
        records = history()
        rows = [r for r in records if r["event"] == "window-profile"]
        # Ten slower members change one segment's P95, but not the combined P95.
        for i in range(pacing.MOVING, pacing.MOVING + 10):
            rows[i]["hostIntervalNs"] = 2000
        rows[pacing.MOVING - 1]["hostIntervalNs"] = 9000
        for previous, row in zip(rows, rows[1:]):
            row["hostStartNs"] = previous["hostStartNs"] + row["hostIntervalNs"]
        result = pacing.check(records, "uncapped", "off")
        self.assertEqual(result["moving"]["p95Ns"], 2000)
        self.assertEqual(result["sample"]["p95Ns"], 1000)
        self.assertEqual(result["sample"]["maximumNs"], 2000)
        self.assertEqual(result["allIntervals"]["maximumNs"], 9000)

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
