"""Controlled refusal records for the reader. No successful GPU receipts are synthesized."""

from pathlib import Path
import sys
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))
from check_offscreen import check_recovery


class TestAttempts(unittest.TestCase):
    def setUp(self):
        self.refusal = dict(operation=10, after=3, result="retry")
        self.drain = dict(sequence=3, point=3, throughEdit=1026, afterAttempt=4,
                          cancelled=False, reason="recovery")

    def recover(self, observed=True, number=1):
        return check_recovery(self.refusal, self.drain, observed, 3, 1026, 4, number)

    def test_attempt_identity(self):
        self.assertEqual(self.recover(False), 10)
        graph = dict(status="none", graph=0, submission=0, point=0)
        self.refusal["execution"] = graph
        self.assertEqual(self.recover(), 10)
        graph.update(status="not-enqueued", graph=11, submission=12)
        self.assertEqual(self.recover(number=3), 12)
        for change in (dict(point=1), dict(submission=0), dict(graph=10), dict(status="submitted")):
            with self.subTest(change=change), self.assertRaises(ValueError):
                self.refusal["execution"] = dict(graph, **change)
                self.recover()
        self.refusal["execution"] = graph
        with self.assertRaises(ValueError):
            self.recover(False)
        with self.assertRaises(ValueError):
            self.recover(number=4)

    def test_cancellation(self):
        self.refusal.update(result="cancellation-pending",
                            execution=dict(status="not-enqueued", graph=11, submission=12, point=0))
        with self.assertRaises(ValueError):
            self.recover()
        self.drain["cancelled"] = True
        self.assertEqual(self.recover(), 12)
        self.refusal["execution"].update(status="failed", submission=0)
        self.assertEqual(self.recover(), 11)
        del self.refusal["execution"]
        self.assertEqual(self.recover(False), 10)
        self.drain["afterAttempt"] += 1
        with self.assertRaises(ValueError):
            self.recover(False)

    def test_stop(self):
        for result in ("terminal", "invalid", "unknown"):
            with self.subTest(result=result), self.assertRaises(ValueError):
                self.refusal["result"] = result
                self.recover(False)


if __name__ == "__main__":
    unittest.main()
