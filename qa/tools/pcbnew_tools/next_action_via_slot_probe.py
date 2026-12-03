"""Local GUI probe for via activation and cancellation. See the repository README."""

import argparse
import json
import threading
import time
from http.server import ThreadingHTTPServer

from next_action_supersession_probe import Handler


class ViaHandler(Handler):
    def do_GET(self):
        probe = self.server
        if self.path in ("/release/1", "/release/2"):
            with probe.lock:
                if self.path == "/release/1" and probe.started is None:
                    probe.started = time.monotonic()
                probe.release[int(self.path[-1]) - 1].set()
        elif self.path != "/status":
            return super().do_GET()
        with probe.lock:
            body = json.dumps(probe.status).encode()
        self.send_response(200)
        self.send_header("Content-Type", "application/json")
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)


class ViaProbe(ThreadingHTTPServer):
    def __init__(self, port):
        super().__init__(("127.0.0.1", port), ViaHandler)
        self.lock = threading.Lock()
        self.release = [threading.Event(), threading.Event()]
        self.started = None
        self.status = {"events": [], "first_read": False, "stale_read": False, "timeout": False,
                       "visible_count": None, "read_roundtrip_ms": None}

    def response(self, messages):
        wait = {"role": "assistant", "content": '{"decision_kind":"wait"}'}
        start = next((i for i in range(len(messages) - 1, -1, -1)
                      if messages[i]["role"] == "user" and isinstance(messages[i]["content"], str)
                      and '"observation"' in messages[i]["content"]), None)
        if start is None:
            return wait
        raw = messages[start]["content"]
        # The fixed IDs below are issued only once each, in these two episodes.
        for message in reversed(messages[start + 1:]):
            call_id = message.get("tool_call_id")
            if call_id not in ("via_read_1", "via_read_2"):
                continue
            with self.lock:
                if call_id == "via_read_2":
                    self.status["stale_read"] = True
                else:
                    envelope = json.loads(message["content"])
                    result = envelope["result"]
                    self.status["first_read"] = (envelope["provenance"]["executed"]
                                                 and result["ok"] and result["status"] == "success")
                    if self.status["first_read"]:
                        payload = result["payload"]
                        observed = payload.get("preview", payload)["observation"]
                        self.status["visible_count"] = observed["editor_state"]["visible_count"]
                        self.status["read_roundtrip_ms"] = round((time.monotonic() - self.started) * 1000)
            return wait
        packet, _ = json.JSONDecoder().raw_decode(raw.removeprefix("User request:\n").lstrip())
        observation = packet["observation"]
        if "attempt" in packet or observation["editor_state"]["tool_state"] != "placing_via":
            return wait
        sequence = observation["activity"]["sequence"]
        with self.lock:
            self.status["events"].append(sequence)
            index = len(self.status["events"])
        print(f"VIA {index}: sequence {sequence}", flush=True)
        if index > 2:
            return wait
        if not self.release[index - 1].wait(180):
            with self.lock:
                self.status["timeout"] = True
            return wait
        return {"role": "assistant", "tool_calls": [
            {"id": f"via_read_{index}", "type": "function",
             "function": {"name": "observation_read", "arguments": "{}"}}]}


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--port", type=int, default=55572)
    with ViaProbe(parser.parse_args().port) as server:
        print(f"http://127.0.0.1:{server.server_port}/v1", flush=True)
        try:
            server.serve_forever()
        finally:
            for release in server.release:
                release.set()
        with server.lock:
            status = server.status.copy()
        print(json.dumps(status), flush=True)
        events = status["events"]
        passed = len(events) == 3 and events == sorted(set(events)) and status["first_read"]
        raise SystemExit(0 if passed and not status["stale_read"] and not status["timeout"] else 1)
