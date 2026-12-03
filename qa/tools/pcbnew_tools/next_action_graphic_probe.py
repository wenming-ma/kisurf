"""Exercise actual drawing events on a disposable ECC83 board using a loopback profile.

Select a user drawing layer, arm Circle, Rectangle or Line, then click the first
point after ARMED. Wait for Preview ready. Tab accepts; a manual second click
overrides it instead. Inspect the saved board independently in either case.
"""

import argparse
import json
from pathlib import Path
import tempfile

from next_action_supersession_probe import Probe


class GraphicProbe(Probe):
    def __init__(self, board, port):
        super().__init__(port)
        self.lockfile = board.with_name("~" + board.name + ".lck")
        self.reviewed = False
        self.gesture = None

    def response(self, messages):
        def decision(kind, **fields):
            return {"role": "assistant", "content": json.dumps({"decision_kind": kind, **fields})}

        text = next((m["content"] for m in reversed(messages) if m["role"] == "user"
                     and isinstance(m["content"], str) and '"observation"' in m["content"]), None)
        if not text or not self.lockfile.is_file() or self.reviewed:
            return decision("wait")
        packet, _ = json.JSONDecoder().raw_decode(text.removeprefix("User request:\n").lstrip())
        obs = packet["observation"]
        if obs["editor_state"]["tool_state"] != "drawing_shape":
            return decision("wait")
        seq = obs["activity"]["sequence"]
        attempt = packet.get("attempt", {}).get("attempt_id", 0)
        prefix = f"graphic_{seq}_{attempt}_"
        results = [json.loads(m["content"])["result"] for m in messages if m["role"] == "tool"
                   and m.get("tool_call_id", "").startswith(prefix)]
        if any(not r.get("ok") for r in results):
            print("REFUSED", [(r.get("error_code"), r.get("message")) for r in results], flush=True)
            return decision("abandon" if attempt else "wait")

        def call(name, args):
            return {"role": "assistant", "tool_calls": [{"id": prefix + str(len(results)),
                    "type": "function", "function": {"name": name, "arguments": json.dumps(args)}}]}

        if not results:
            return call("observation_read", {})
        work = results[0]["payload"]["observation"]["structured_facts"]["work_state_packet"]
        target = work["planning_target"]
        if "fixed_start" not in target:
            self.gesture = target["gesture"]
            print("ARMED", target, flush=True)
            return decision("wait")
        if target["gesture"] != self.gesture:
            return decision("wait")
        if not attempt:
            print("FIXED", target, flush=True)
            return decision("attempt")
        shape = target["shape_type"]
        origin = target["fixed_start"]
        geometry = ({"center": origin, "radius": 1000000} if shape == "circle" else
                    {"start": origin, "end": {"x": origin["x"] + 2000000,
                                              "y": origin["y"] + (0 if shape == "segment" else 1000000)}})
        script = (f"session.create_shape(shape_type={shape!r}, geometry={geometry!r}, "
                  f"layer={target['layer']!r}, width={target['width']!r})")
        calls = [("kisurf_run_script", {"script": script}), ("kisurf_get_board_view", {}),
                 ("validate_hidden_attempt", {})]
        if len(results) <= len(calls):
            return call(*calls[len(results) - 1])
        self.reviewed = True
        print("REVIEWED", shape, target["layer"], target["width"], geometry, flush=True)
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
    with GraphicProbe(board, args.port) as server:
        print(f"http://127.0.0.1:{server.server_port}/v1", flush=True)
        server.serve_forever()
        raise SystemExit(0 if server.reviewed else 1)
