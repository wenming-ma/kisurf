"""Regression checks for the routing GUI probe's pass/fail criteria."""

from concurrent.futures import ThreadPoolExecutor
import json
import unittest

from next_action_supersession_probe import Probe


def observation(seq, anchor, doc="board"):
    packet = {"observation": {"kind": "routing", "activity": {"sequence": seq},
                              "context_version": {"document_id": doc, "work_anchor_fingerprint": anchor}}}
    return [{"role": "user", "content": json.dumps(packet)}]


class RoutingProbeTest(unittest.TestCase):
    def trajectory(self, replacements, *, stale=False):
        with Probe(0) as probe, ThreadPoolExecutor(1) as worker:
            first = worker.submit(probe.response, observation(1, "start"))
            try:
                self.assertTrue(probe.held.wait(2))
                self.assertFalse(probe.passed())
                for args in replacements:
                    probe.response(observation(*args))
                call = first.result(timeout=2)["tool_calls"][0]
                if stale:
                    probe.response([{"role": "tool", "tool_call_id": call["id"]}])
                return probe.passed()
            finally:
                probe.release.set()

    def test_one_new_landing(self):
        self.assertTrue(self.trajectory([(2, "landing")]))

    def test_reject_false_positives(self):
        for replacements in (
                [(2, "start")], [(1, "landing")], [(2, "")],
                [(2, "landing", "other-board")], [(2, "landing"), (3, "unexpected")]):
            with self.subTest(replacements=replacements):
                self.assertFalse(self.trajectory(replacements))
        self.assertFalse(self.trajectory([(2, "landing")], stale=True))


if __name__ == "__main__":
    unittest.main()
