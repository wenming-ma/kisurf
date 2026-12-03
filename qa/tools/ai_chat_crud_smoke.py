"""Loopback-only Chat panel acceptance fixture for a disposable pic_programmer board.

Run this file, configure a temporary OpenAI-compatible profile with the URL it
prints, model 'kisurf-qa', and dummy key 'local-qa'. Send the printed command
in a new Chat. The editor, tool executor, Python SDK and undo stack are real.
Only the model decisions are scripted. Never point this at a working board.
"""

import argparse
import json
import secrets
import time
from http.server import BaseHTTPRequestHandler, HTTPServer


ORIGIN = {"x": 100_125_000, "y": 80_125_000}
DELTA = {"x": 500_000, "y": 250_000}
MOVED = {axis: ORIGIN[axis] + DELTA[axis] for axis in ORIGIN}
READ = ("kisurf_query_items", {"filter": {"type": "via"}})
UNDO = ("kisurf_undo", {})
SUMMARY = ("kisurf_query_board_summary", {})


def script(expression):
    return "kisurf_run_script", {"script": "with session.step('QA via'):\n    " + expression}


def check(condition, message):
    if not condition:
        raise ValueError(message)


def inventory(result):
    items = result["payload"]["items"]
    table = {item["handle"]["uuid"]: item["geometry"]["position"] for item in items}
    check(len(table) == len(items), "Duplicate via handle")
    return table


def trajectory():
    baseline = (yield SUMMARY)["payload"]["summary"]
    check((baseline["track_segments"], baseline["vias"], baseline["footprints"],
           baseline["pads"]) == (370, 6, 63, 247), "Not the expected demo board; refusing to edit")
    original = inventory((yield READ))
    check(len(original) == 6, "Expected six existing vias; refusing to edit")
    check(all(p not in (ORIGIN, MOVED) for p in original.values()), "Test positions occupied")
    yield script(f"session.create_via(position={ORIGIN}, net='GND', diameter=600000, drill=300000)")
    created = inventory((yield READ))
    added = set(created) - set(original)
    check(len(added) == 1, "Create did not add exactly one via")
    handle = added.pop()

    def verify(actual, position):
        expected = original.copy()
        if position is not None:
            expected[handle] = position
        check(actual == expected, "Via identities or positions do not match the expected live board")

    verify(created, ORIGIN)
    handles = [{"uuid": handle}]
    yield script(f"session.move_items(handles={handles!r}, delta={DELTA})")
    verify(inventory((yield READ)), MOVED)
    yield script(f"session.delete_items(handles={handles!r})")
    verify(inventory((yield READ)), None)
    for position in (MOVED, ORIGIN, None):
        yield UNDO
        verify(inventory((yield READ)), position)
    check((yield SUMMARY)["payload"]["summary"] == baseline, "Final board summary differs")


class Fixture(BaseHTTPRequestHandler):
    def log_message(self, *_):
        pass  # No headers, board data or user messages in the QA log.

    def do_POST(self):
        server = self.server
        if (self.path != "/v1/chat/completions"
                or self.headers.get("Authorization") != "Bearer local-qa"):
            self.send_error(403)
            return
        request = {}
        try:
            size = int(self.headers["Content-Length"])
            check(0 < size <= 8 * 1024 * 1024, "Invalid fixture request size")
            request = json.loads(self.rfile.read(size))
            check(request["model"] == "kisurf-qa", "Wrong fixture model")
            messages = request["messages"]
            user = next((m for m in reversed(messages) if m["role"] == "user"), {})
            check(server.command in str(user.get("content", "")), "Missing opt-in smoke command")
            if server.call_id is None:
                tool = next(server.steps)
            else:
                msg = messages[-1]
                check(msg["role"] == "tool" and msg.get("tool_call_id") == server.call_id,
                      "Missing or mismatched tool result")
                envelope = json.loads(msg["content"])
                check(envelope["provenance"]["tool_call_id"] == server.call_id,
                      "Result provenance did not match the tool call")
                result = envelope["result"]
                check(result.get("ok") is True,
                      f"{server.tool_name} failed: {result.get('error_code', 'missing ok')}")
                tool = server.steps.send(result)
            server.call_id = "qa_" + secrets.token_hex(8)
            server.tool_name, args = tool
            check(server.tool_name in [t["function"]["name"] for t in request["tools"]],
                  "Requested tool not present in model projection")
            call = {"id": server.call_id, "type": "function",
                    "function": {"name": server.tool_name, "arguments": json.dumps(args)}}
            content = {"role": "assistant", "tool_calls": [call]}
            finish = "tool_calls"
            print("Calling", server.tool_name, flush=True)
        except StopIteration:
            server.done = server.passed = True
            content = {"role": "assistant", "content": "PASS: verified live create, move, delete and native undo; original vias restored."}
            finish = "stop"
        except (KeyError, TypeError, ValueError) as exc:
            server.done = True
            content = {"role": "assistant", "content": f"FAIL: {exc}"}
            finish = "stop"
        if server.done:
            print(content["content"], flush=True)
        if request.get("stream"):
            if "tool_calls" in content:
                content["tool_calls"][0]["index"] = 0
            chunks = [{"choices": [{"index": 0, "delta": content, "finish_reason": None}]},
                      {"choices": [{"index": 0, "delta": {}, "finish_reason": finish}]}]
            data = "".join("data: " + json.dumps(c) + "\n\n" for c in chunks) + "data: [DONE]\n\n"
            mime = "text/event-stream"
        else:
            data = json.dumps({"choices": [{"index": 0, "message": content, "finish_reason": finish}]})
            mime = "application/json"
        body = data.encode()
        self.send_response(200)
        self.send_header("Content-Type", mime)
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--port", type=int, default=0)
    with HTTPServer(("127.0.0.1", parser.parse_args().port), Fixture) as srv:
        srv.command = "Run disposable board CRUD test " + secrets.token_hex(5)
        srv.steps = trajectory()
        srv.done = srv.passed = False
        srv.call_id = None
        srv.timeout = 1
        print(f"http://127.0.0.1:{srv.server_port}/v1\n{srv.command}", flush=True)
        deadline = time.monotonic() + 600
        while not srv.done and time.monotonic() < deadline:
            srv.handle_request()
        raise SystemExit(0 if srv.passed else 1)
