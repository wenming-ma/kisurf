"""Local provider for the ECC83 route-accept GUI smoke. Start on C1 pad 1
on F.Cu in a temporary copy of ecc83-pp_v2. Accept the first two legs with
Tab, without clicking a new start point. The third uses a different width
and must be refused. Finish the local router and inspect the saved copy.
"""

import argparse
import json
from pathlib import Path

from next_action_supersession_probe import Probe


class Ecc83Probe(Probe):
    legs = [((133100000, 102900000), (136100000, 102900000), 863600),
            ((136100000, 102900000), (136100000, 105900000), 863600),
            ((136100000, 105900000), (138100000, 105900000), 400000)]

    def __init__(self, board):
        super().__init__(55570)
        self.lockfile = board.with_name("~" + board.name + ".lck")
        self.reviews = {}

    def response(self, messages):
        def answer(**value):
            return {"role": "assistant", "content": json.dumps(value)}

        text = next((m["content"] for m in reversed(messages) if m["role"] == "user"
                     and isinstance(m["content"], str) and '"observation"' in m["content"]), None)
        if not text:
            return answer(decision_kind="wait")
        packet, _ = json.JSONDecoder().raw_decode(text.removeprefix("User request:\n").lstrip())
        obs = packet["observation"]
        if obs["kind"] != "routing" or not self.lockfile.is_file():
            return answer(decision_kind="wait")
        seq = obs["activity"]["sequence"]
        if "attempt" not in packet:
            if len(self.reviews) >= len(self.legs):
                return answer(decision_kind="wait")
            call_id = f"candidate_query_{seq}"
            receipt = next((json.loads(m["content"])["result"] for m in reversed(messages)
                            if m["role"] == "tool" and m.get("tool_call_id") == call_id), None)
            if receipt is None:
                print("ROUTE", seq, flush=True)
                return {"role": "assistant", "tool_calls": [
                    {"id": call_id, "type": "function", "function": {
                        "name": "kisurf_query_candidates", "arguments": "{}"}}]}
            if not receipt.get("ok"):
                print("QUERY REFUSED", receipt.get("error_code"), flush=True)
                return answer(decision_kind="abandon")
            print("OBSERVED", seq, receipt["payload"]["candidate_count"], "not selected", flush=True)
            return answer(decision_kind="attempt")
        prefix = f"route_{seq}_{packet['attempt']['attempt_id']}_"
        results = [json.loads(m["content"])["result"] for m in messages
                   if m["role"] == "tool" and m.get("tool_call_id", "").startswith(prefix)]
        for result in results:
            if not result.get("ok"):
                print("REFUSED", result.get("error_code"), result.get("message"), flush=True)
                return answer(decision_kind="abandon")

        index = self.reviews.get(seq, len(self.reviews))
        if index >= len(self.legs):
            return answer(decision_kind="abandon")
        start, end, width = self.legs[index]
        tools = [
            ("kisurf_run_script", {"script": "session.create_track_segment("
             f"start={{'x':{start[0]},'y':{start[1]}}},end={{'x':{end[0]},'y':{end[1]}}},"
             f"layer='F.Cu',net='Net-(P3-P1)',width={width})"}),
            ("kisurf_get_board_view", {}),
            ("validate_hidden_attempt", {}),
        ]
        if len(results) < len(tools):
            name, arguments = tools[len(results)]
            print("CALL", name, flush=True)
            return {"role": "assistant", "tool_calls": [
                {"id": prefix + str(len(results)), "type": "function",
                 "function": {"name": name, "arguments": json.dumps(arguments)}}]}
        self.reviews[seq] = index
        print("REVIEWED", seq, start, end, width, flush=True)
        return answer(decision_kind="publish", review_basis=dict.fromkeys(
            ["self_review_passed", "validation_passed", "render_valid", "budget_within_limits"], True))


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("board", type=Path)
    board = parser.parse_args().board.resolve(strict=True)
    if board.name != "ecc83-pp_v2.kicad_pcb":
        parser.error("expected the temporary ECC83 demo copy")
    with Ecc83Probe(board) as server:
        print("http://127.0.0.1:55570/v1 (temporary local-qa profile)", flush=True)
        server.serve_forever()
