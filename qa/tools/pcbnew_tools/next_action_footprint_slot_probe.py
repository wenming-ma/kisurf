"""With a temporary ECC83 project, choose a footprint, nudge the cursor,
rotate, flip, cancel and choose it again. Wait for ATTACHED after each change
of pose. No board edits are requested. GET /finish to check the observations.
"""

import argparse
import json
from pathlib import Path
import tempfile

from next_action_supersession_probe import Probe


class FootprintProbe(Probe):
    def __init__(self, board, port):
        super().__init__(port)
        self.lockfile = board.with_name("~" + board.name + ".lck")
        self.slots = []
        self.invalid = False

    def response(self, messages):
        wait = {"role": "assistant", "content": '{"decision_kind":"wait"}'}
        text = next((m["content"] for m in reversed(messages) if m["role"] == "user"
                     and isinstance(m["content"], str) and '"observation"' in m["content"]), None)
        if not text or not self.lockfile.is_file():
            return wait
        packet, _ = json.JSONDecoder().raw_decode(text.removeprefix("User request:\n").lstrip())
        obs = packet["observation"]
        if obs["editor_state"]["tool_state"] != "placing_footprint":
            return wait
        call_id = f"attached_{obs['activity']['sequence']}"
        result = next((json.loads(m["content"])["result"] for m in reversed(messages)
                       if m.get("tool_call_id") == call_id), None)
        if result is None:
            print("OBSERVE", call_id, flush=True)
            return {"role": "assistant", "tool_calls": [{"id": call_id, "type": "function",
                    "function": {"name": "observation_read", "arguments": '{"scope":"active_tool"}'}}]}
        payload = result.get("payload", {})
        item = payload.get("mode", {}).get("pending_footprint", {})
        with self.lock:
            if (not all(item.get(k) for k in ("uuid", "library_id", "layer"))
                    or not isinstance(item.get("orientation_degrees"), (int, float))
                    or payload.get("scope") != "active_tool" or (self.slots and item == self.slots[-1])):
                self.invalid = True
            self.slots.append(item)
        print("ATTACHED", item, flush=True)
        return wait

    def passed(self):
        with self.lock:
            if self.invalid or len(self.slots) != 4:
                return False
            start, rotated, flipped, replacement = self.slots
            return (start["uuid"] == rotated["uuid"] == flipped["uuid"] != replacement["uuid"]
                    and start["library_id"] == replacement["library_id"]
                    and start["orientation_degrees"] != rotated["orientation_degrees"]
                    and start["layer"] == rotated["layer"] != flipped["layer"])


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("board", type=Path)
    parser.add_argument("--port", type=int, default=55608)
    args = parser.parse_args()
    board = args.board.resolve(strict=True)
    if board.name != "ecc83-pp_v2.kicad_pcb" or not board.is_relative_to(
            Path(tempfile.gettempdir()).resolve()):
        parser.error("expected a temporary ECC83 board copy")
    with FootprintProbe(board, args.port) as server:
        print(f"http://127.0.0.1:{server.server_port}/v1", flush=True)
        server.serve_forever()
        raise SystemExit(0 if server.passed() else 1)
