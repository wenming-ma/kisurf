"""Exercise standalone Place Via in a temporary copy of the real ECC83 board.

Enter Place Via, wait for Preview ready and press Tab, without a canvas click.
Escape the placement tool and save. The saved copy should have exactly one new
0.8/0.4 mm through via at (135.64,95.4) on GND. Use a loopback QA profile.
"""

import argparse
import json
from pathlib import Path
import tempfile

from next_action_supersession_probe import Probe


class ViaAcceptProbe(Probe):
    def __init__(self, board, port):
        super().__init__(port)
        self.lockfile = board.with_name("~" + board.name + ".lck")
        self.reviewed = False

    def response(self, messages):
        def decision(kind, **fields):
            return {"role": "assistant", "content": json.dumps({"decision_kind": kind, **fields})}

        text = next((m["content"] for m in reversed(messages) if m["role"] == "user"
                     and isinstance(m["content"], str) and '"observation"' in m["content"]), None)
        if not text or not self.lockfile.is_file() or self.reviewed:
            return decision("wait")
        packet, _ = json.JSONDecoder().raw_decode(text.removeprefix("User request:\n").lstrip())
        obs = packet["observation"]
        if obs["editor_state"]["tool_state"] != "placing_via":
            return decision("wait")
        if "attempt" not in packet:
            print("PLACEMENT", obs["activity"]["sequence"], flush=True)
            return decision("attempt")
        prefix = f"via_{obs['activity']['sequence']}_{packet['attempt']['attempt_id']}_"
        results = [json.loads(m["content"])["result"] for m in messages if m["role"] == "tool"
                   and m.get("tool_call_id", "").startswith(prefix)]
        for result in results:
            if not result.get("ok"):
                print("REFUSED", result.get("error_code"), result.get("message"), flush=True)
                return decision("abandon")
        tools = [
            ("kisurf_run_script", {"script": "session.create_via(position={'x':135640000,'y':95400000},"
                                   " net='GND', diameter=800000, drill=400000)"}),
            ("kisurf_get_board_view", {}),
            ("validate_hidden_attempt", {}),
        ]
        if len(results) < len(tools):
            name, args = tools[len(results)]
            print("CALL", name, flush=True)
            return {"role": "assistant", "tool_calls": [{"id": prefix + str(len(results)),
                    "type": "function", "function": {"name": name, "arguments": json.dumps(args)}}]}
        self.reviewed = True
        print("REVIEWED", flush=True)
        return decision("publish", review_basis=dict.fromkeys(
            ["self_review_passed", "validation_passed", "render_valid", "budget_within_limits"], True))


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("board", type=Path)
    parser.add_argument("--port", type=int, default=55608)
    args = parser.parse_args()
    board = args.board.resolve(strict=True)
    if board.name != "ecc83-pp_v2.kicad_pcb" or not board.is_relative_to(
            Path(tempfile.gettempdir()).resolve()):
        parser.error("expected a temporary ECC83 board copy")
    with ViaAcceptProbe(board, args.port) as server:
        print(f"http://127.0.0.1:{args.port}/v1", flush=True)
        server.serve_forever()
