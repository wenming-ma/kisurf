"""Loopback-only GUI probe. Route from a pad, then click a new fixed point after
HELD is printed. Leave the router active until REPLACED appears. Use a temporary
OpenAI-compatible profile with the printed URL, model 'qa', and key 'local-qa'.
Stop with GET /finish. No board edits are requested by this probe.
"""

import argparse
import json
import threading
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer


class Probe(ThreadingHTTPServer):
    def __init__(self, port):
        super().__init__(("127.0.0.1", port), Handler)
        self.lock = threading.Lock()
        self.release = threading.Event()
        self.first = None
        self.second = None
        self.stale_continuation = False
        self.timed_out = False

    def response(self, messages):
        wait = {"role": "assistant", "content": '{"decision_kind":"wait"}'}
        if any(m.get("tool_call_id") == "stale_probe" for m in messages):
            with self.lock:
                self.stale_continuation = True
            print("FAIL: stale tool result reached the provider", flush=True)
            return wait
        request = next((m["content"] for m in reversed(messages)
                        if m["role"] == "user" and isinstance(m["content"], str)
                        and '"observation"' in m["content"]), None)
        if request is None:
            return wait
        packet, _ = json.JSONDecoder().raw_decode(request.removeprefix("User request:\n").lstrip())
        observation = packet["observation"]
        if observation["kind"] != "routing" or "attempt" in packet:
            return wait

        seq = observation["activity"]["sequence"]
        with self.lock:
            first_request = self.first is None
            if first_request:
                self.first = seq
            elif seq > self.first and self.second is None:
                self.second = seq
                print(f"REPLACED {self.first} -> {seq}", flush=True)
                self.release.set()
        if not first_request:
            return wait

        print(f"HELD routing event {seq}; fix the next route point now", flush=True)
        if not self.release.wait(90):
            with self.lock:
                self.timed_out = True
            print("FAIL: no replacement arrived before release", flush=True)
        return {"role": "assistant", "tool_calls": [
            {"id": "stale_probe", "type": "function",
             "function": {"name": "observation_read", "arguments": "{}"}}]}


class Handler(BaseHTTPRequestHandler):
    def log_message(self, *args):
        pass

    def assistant_message(self, request):
        return self.server.response(request["messages"])

    def accepts_key(self):
        return self.headers.get("Authorization") == "Bearer local-qa"

    def do_POST(self):
        if self.path != "/v1/chat/completions" or not self.accepts_key():
            return self.send_error(403)
        try:
            length = int(self.headers["Content-Length"])
            if not 0 < length <= 4 * 1024 * 1024:
                return self.send_error(413)
            req = json.loads(self.rfile.read(length))
            message = self.assistant_message(req)
        except (ValueError, KeyError, TypeError):
            return self.send_error(400)

        finish = "tool_calls" if "tool_calls" in message else "stop"
        if req.get("stream"):
            if "tool_calls" in message:
                message["tool_calls"][0]["index"] = 0
            chunks = [{"index": 0, "delta": message, "finish_reason": None},
                      {"index": 0, "delta": {}, "finish_reason": finish}]
            body = "".join("data: " + json.dumps({"choices": [c]}) + "\n\n" for c in chunks)
            body += "data: [DONE]\n\n"
            mime = "text/event-stream"
        else:
            body = json.dumps({"choices": [{"index": 0, "message": message, "finish_reason": finish}]})
            mime = "application/json"
        try:
            data = body.encode()
            self.send_response(200)
            self.send_header("Content-Type", mime)
            self.send_header("Content-Length", str(len(data)))
            self.end_headers()
            self.wfile.write(data)
        except ConnectionError:
            pass  # An aborted first HTTP request is expected.

    def do_GET(self):
        if self.path != "/finish":
            return self.send_error(404)
        self.send_response(204)
        self.end_headers()
        self.server.shutdown()


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--port", type=int, default=55570)
    with Probe(parser.parse_args().port) as server:
        print(f"http://127.0.0.1:{server.server_port}/v1", flush=True)
        try:
            server.serve_forever()
        finally:
            with server.lock:
                passed = server.second is not None and not server.timed_out and not server.stale_continuation
            server.release.set()
        raise SystemExit(0 if passed else 1)
