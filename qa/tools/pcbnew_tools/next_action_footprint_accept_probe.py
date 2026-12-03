"""Review a landing for an attached 0805 resistor on a temporary ECC83 PCB.
Copy the ColdFire demo's R_0805_2012Metric into the temporary footprints.pretty.
Choose that footprint. After preview, Tab accepts; alternatively
click somewhere else before Tab. Check the saved instance UUID and position.
"""

import argparse
import json
from pathlib import Path
import tempfile

from next_action_supersession_probe import Probe


class LandingProbe(Probe):
    def __init__(self, board, port, xy):
        super().__init__(port)
        self.lockfile = board.with_name("~" + board.name + ".lck")
        self.reviewed = False
        self.xy = dict(zip(("x", "y"), (round(v * 1_000_000) for v in xy)))

    def response(self, messages):
        def decision(kind, **extra):
            return {"role": "assistant", "content": json.dumps({"decision_kind": kind, **extra})}

        text = next((m["content"] for m in reversed(messages) if m["role"] == "user"
                     and isinstance(m["content"], str) and '"observation"' in m["content"]), None)
        if not text or self.reviewed or not self.lockfile.exists():
            return decision("wait")
        packet, _ = json.JSONDecoder().raw_decode(text.removeprefix("User request:\n").lstrip())
        obs = packet["observation"]
        if obs["editor_state"]["tool_state"] != "placing_footprint":
            return decision("wait")
        attempt = packet.get("attempt", {}).get("attempt_id", 0)
        prefix = f"landing_{obs['activity']['sequence']}_{attempt}_"
        results = [json.loads(m["content"])["result"] for m in messages if m["role"] == "tool"
                   and m.get("tool_call_id", "").startswith(prefix)]

        def call(name, args):
            print("CALL", name, flush=True)
            return {"role": "assistant", "tool_calls": [{"id": prefix + str(len(results)),
                    "type": "function", "function": {"name": name, "arguments": json.dumps(args)}}]}

        if any(not r.get("ok") for r in results):
            print("REFUSED", [(r.get("error_code"), r.get("message")) for r in results], flush=True)
            return decision("abandon" if attempt else "wait")
        if not results:
            return call("observation_read", {"scope": "active_tool"})
        item = results[0]["payload"]["mode"]["pending_footprint"]
        if not item["library_id"].endswith(":R_0805_2012Metric"):
            return decision("abandon" if attempt else "wait")
        if not attempt:
            return decision("attempt")
        script = f"session.move_items(handles={[item['handle']]!r}, target_positions={self.xy!r})"
        sequence = [("kisurf_run_script", {"script": script}), ("kisurf_get_board_view", {}),
                    ("validate_hidden_attempt", {})]
        if len(results) <= len(sequence):
            return call(*sequence[len(results) - 1])
        self.reviewed = True
        print("REVIEWED", item["uuid"], self.xy, flush=True)
        return decision("publish", review_basis=dict.fromkeys(
            ("self_review_passed", "validation_passed", "render_valid", "budget_within_limits"), True))


if __name__ == "__main__":
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("board", type=Path)
    p.add_argument("--xy-mm", type=float, nargs=2, required=True)
    p.add_argument("--port", type=int, default=55608)
    args = p.parse_args()
    board = args.board.resolve(strict=True)
    if board.name != "ecc83-pp_v2.kicad_pcb" or not board.is_relative_to(Path(tempfile.gettempdir()).resolve()):
        p.error("expected a temporary ECC83 board")
    with LandingProbe(board, args.port, args.xy_mm) as server:
        print(f"http://127.0.0.1:{server.server_port}/v1", flush=True)
        server.serve_forever()
        raise SystemExit(0 if server.reviewed else 1)
