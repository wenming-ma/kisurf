"""GUI Stop smoke: use the printed video board copy and loopback profile.

Send the four printed prompts in order. Stop HOLD using the native button;
check "Stopped request #2". SELF-STOP should show "Stopped request #3".
After CRUD completes, GET /finish to verify the provider trajectory.
"""

import argparse
from pathlib import Path
import shutil
import tempfile
import threading

from chat_via_array_probe import Probe as ArrayProbe


class StopProbe(ArrayProbe):
    def __init__(self, port):
        super().__init__(port)
        self.held = threading.Event()
        self.release = threading.Event()
        self.started = self.self_stopped = self.unexpected = False
        source = Path(__file__).resolve().parents[3] / "demos" / "video"
        self.board = Path(tempfile.mkdtemp(prefix="kisurf-chat-stop-")) / "video.kicad_pcb"
        for dest in (self.board, self.board.with_suffix(".kicad_pro")):
            shutil.copy2(source / dest.name, dest)

    def response(self, messages):
        def say(text):
            return {"role": "assistant", "content": text}

        def tool(call_id, name, arguments):
            return {"role": "assistant", "tool_calls": [
                {"id": call_id, "type": "function", "function": {"name": name, "arguments": arguments}}]}

        if any(m.get("tool_call_id") in {"late_read", "self_stop"} for m in messages):
            self.unexpected = True
            print("FAIL: a stopped request continued", flush=True)
            return say("Stopped request continued.")
        prompt = next((str(m.get("content")) for m in reversed(messages) if m["role"] == "user"), "")
        if f"READY {self.marker}" in prompt:
            self.started = True
            return say("Ready.")
        if self.started and f"HOLD {self.marker}" in prompt:
            self.held.set()
            print("HELD: click Stop; expect request #2", flush=True)
            if not self.release.wait(180):
                self.unexpected = True
            return tool("late_read", "kisurf_query_board_summary", "{}")
        if self.held.is_set() and f"SELF-STOP {self.marker}" in prompt:
            self.self_stopped = True
            self.release.set()
            print("Self-stop via semantic action; expect request #3", flush=True)
            return tool("self_stop", "kisurf_invoke_semantic_ui_action",
                        '{"node_id":"agent.stop","action":"invoke"}')
        if self.self_stopped and f"CRUD {self.marker}" in prompt:
            return super().response(messages)
        return say("Waiting for the matching probe prompt.")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--port", type=int, default=55570)
    with StopProbe(parser.parse_args().port) as probe:
        print(f"Board: {probe.board}\nhttp://127.0.0.1:{probe.server_port}/v1", flush=True)
        for command in ("READY", "HOLD", "SELF-STOP", "CRUD"):
            print(command, probe.marker, flush=True)
        try:
            probe.serve_forever()
        finally:
            probe.release.set()
        raise SystemExit(0 if probe.passed and not probe.unexpected else 1)
