"""Board Setup GUI smoke: use a temporary copy of pic_programmer and the local-qa profile.

Enable Next Action, open Text & Graphics / Defaults and switch grid cells. The
probe proposes 0.23 mm for the Silk Layers line thickness. Accept with Tab, then
Cancel and reopen to check the old value; repeat with OK to check persistence.
Changing cells before acceptance must remove the old proposal.
"""

import argparse
import json
import tempfile
from pathlib import Path

from next_action_supersession_probe import Handler, Probe


class GridHandler(Handler):
    def log_request(self, code="-", size="-"):
        if isinstance(code, int) and code >= 400:
            print("HTTP REFUSED", code, flush=True)


class GridProbe(Probe):
    def __init__(self, board):
        super().__init__(55570)
        self.RequestHandlerClass = GridHandler
        self.lockfile = board.with_name("~" + board.name + ".lck")

    def response(self, messages):
        def answer(kind, **more):
            return {"role": "assistant", "content": json.dumps({"decision_kind": kind, **more})}

        request = next((m["content"] for m in reversed(messages) if m["role"] == "user"
                        and isinstance(m["content"], str) and '"observation"' in m["content"]), None)
        if not request or not self.lockfile.is_file():
            print("WAIT", "missing observation" if not request else "QA board is not open", flush=True)
            return answer("wait")
        packet, _ = json.JSONDecoder().raw_decode(request.removeprefix("User request:\n").lstrip())
        obs = packet["observation"]
        if obs["kind"] != "panel":
            print("WAIT", obs["kind"], flush=True)
            return answer("wait")
        seq = obs["activity"]["sequence"]
        prefix = f"grid_{seq}_{packet.get('attempt', {}).get('attempt_id', 0)}_"
        receipts = [json.loads(m["content"])["result"] for m in messages
                    if m["role"] == "tool" and m.get("tool_call_id", "").startswith(prefix)]

        def call(name, **args):
            print("CALL", seq, name, flush=True)
            return {"role": "assistant", "tool_calls": [
                {"id": prefix + str(len(receipts)), "type": "function", "function": {
                    "name": name, "arguments": json.dumps(args)}}]}

        for receipt in receipts:
            if not receipt.get("ok"):
                print("REFUSED", receipt.get("error_code"), receipt.get("message"), flush=True)
                return answer("abandon")
        scope = dict(kind="cell", panel_id="board_setup.defaults", surface_id="board_setup.defaults",
                     table_id="defaults.grid", row_id="r0", column_id="c0")
        if "attempt" not in packet:
            if not receipts:
                return call("observation_read")
            if "board_setup.defaults" not in json.dumps(receipts[-1]):
                print("WAIT outside Defaults", seq, flush=True)
                return answer("wait")
            return answer("attempt", opportunity_type="structured_surface", target_scope=scope)
        steps = [
            ("kisurf_run_script", {"script": "session.apply_surface_patch("
             "surface_id='board_setup.defaults',table_id='defaults.grid',"
             "patch={'kind':'SurfacePatch','operations':[{'op':'set_cell','row_id':'r0',"
             "'column_id':'c0','value':'0.23 mm'}]},write_policy='allow_overwrite',"
             f"target_scope={scope!r})"}),
            ("kisurf_get_board_view", {}), ("validate_hidden_attempt", {})]
        if len(receipts) < len(steps):
            name, args = steps[len(receipts)]
            return call(name, **args)
        print("REVIEWED", seq, "r0/c0 = 0.23 mm", flush=True)
        return answer("publish", review_basis=dict.fromkeys(
            ["self_review_passed", "validation_passed", "render_valid", "budget_within_limits"], True))


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("board", type=Path)
    board = parser.parse_args().board.resolve(strict=True)
    if not board.is_relative_to(Path(tempfile.gettempdir()).resolve()) or board.suffix != ".kicad_pcb":
        parser.error("open a temporary PCB copy, not the original")
    with GridProbe(board) as server:
        print("Ready: http://127.0.0.1:55570/v1", flush=True)
        server.serve_forever()
