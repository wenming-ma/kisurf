"""Loopback GUI check on a disposable video board. Use the printed URL and
key local-qa. Send FAIL, "What is a via?", then the array prompt. The first
answer should be a System notice. The other two must be Agent messages.
GET /finish after the third answer.
"""

import argparse
import json

from chat_via_array_probe import Probe as ArrayProbe
from next_action_supersession_probe import Handler


class SimulatedHttpError(Exception):
    pass


class OutcomeHandler(Handler):
    def do_POST(self):
        try:
            super().do_POST()
        except SimulatedHttpError:
            data = json.dumps({"error": {"message": self.server.diagnostic}}).encode()
            self.send_response(400)
            self.send_header("Content-Type", "application/json")
            self.send_header("Content-Length", str(len(data)))
            self.end_headers()
            self.wfile.write(data)

    def assistant_message(self, request):
        server = self.server
        messages = request["messages"]
        prompt = next((str(m["content"]) for m in reversed(messages) if m["role"] == "user"), "")
        if self.server.diagnostic in json.dumps(messages):
            server.failed = True
            return {"role": "assistant", "content": "A local diagnostic leaked into model messages."}
        if not request.get("tools") or request.get("tool_choice") != "auto":
            server.failed = True
            return {"role": "assistant", "content": "Expected optional tools."}
        if "FAIL" in prompt and server.marker not in prompt and not server.fault_sent:
            server.fault_sent = True
            print("Returning HTTP 400.", flush=True)
            raise SimulatedHttpError
        if "What is a via?" in prompt and server.fault_sent and server.marker not in prompt:
            server.explained = True
            return {"role": "assistant", "content": "A via connects copper on different layers."}
        if not server.explained or server.marker not in prompt:
            server.failed = True
            return {"role": "assistant", "content": "Unexpected prompt."}
        reply = server.response(messages)
        if server.passed:
            reply["content"] += " HTTP 502 means Bad Gateway."
        return reply


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--port", type=int, default=55574)
    with ArrayProbe(parser.parse_args().port) as probe:
        probe.RequestHandlerClass = OutcomeHandler
        probe.diagnostic = "QA-PROJECT-NOT-FOUND-" + probe.marker
        probe.fault_sent = probe.explained = probe.failed = False
        print(f"http://127.0.0.1:{probe.server_port}/v1  FAIL / What is a via? / {probe.marker}", flush=True)
        probe.serve_forever()
        raise SystemExit(0 if probe.passed and probe.explained and probe.fault_sent and not probe.failed else 1)
