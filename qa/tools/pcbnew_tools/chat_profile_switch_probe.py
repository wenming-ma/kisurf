"""GUI profile switch on the video fixture. Use two temporary OpenAI-compatible
profiles: A and B at the printed URLs, models qa-a/qa-b and keys qa-key-a/b
(qa-key-a for A, qa-key-b for B). Send HOLD to A, switch to B while waiting,
GET /release on A, then send the printed array prompt. GET /finish on B.
"""

import argparse
import threading
from contextlib import ExitStack
from http.server import ThreadingHTTPServer

from chat_via_array_probe import Probe as ArrayProbe
from next_action_supersession_probe import Handler


class ProfileHandler(Handler):
    def accepts_key(self):
        correct = self.headers.get("Authorization") == "Bearer qa-key-" + self.server.profile
        self.server.failed |= not correct
        return correct

    def assistant_message(self, request):
        if request["model"] != "qa-" + self.server.profile:
            self.server.failed = True
            raise ValueError("Wrong model for endpoint")
        return super().assistant_message(request)

    def do_GET(self):
        if self.path == "/release" and self.server.profile == "a":
            self.server.release.set()
            self.send_response(204)
            self.end_headers()
        else:
            super().do_GET()


class FirstProfile(ThreadingHTTPServer):
    profile = "a"

    def __init__(self, port):
        super().__init__(("127.0.0.1", port), ProfileHandler)
        self.release = threading.Event()
        self.calls = 0
        self.failed = self.passed = False

    def response(self, messages):
        self.calls += 1
        if self.calls == 1 and "HOLD" in str(messages[-1]["content"]):
            print("A: held; switch profile before release", flush=True)
            if not self.release.wait(180):
                self.failed = True
            return {"role": "assistant", "tool_calls": [{"id": "profile_read", "type": "function",
                    "function": {"name": "kisurf_query_board_summary", "arguments": "{}"}}]}
        self.passed = self.calls == 2 and any(
            m.get("tool_call_id") == "profile_read" and "7932" in str(m.get("content")) for m in messages)
        self.failed |= not self.passed
        print("A: verified board tool continuation:", self.passed, flush=True)
        return {"role": "assistant", "content": "Finished on A."}


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--port-a", type=int, default=55574)
    parser.add_argument("--port-b", type=int, default=55575)
    args = parser.parse_args()
    with ExitStack() as stack:
        a = stack.enter_context(FirstProfile(args.port_a))
        b = stack.enter_context(ArrayProbe(args.port_b))
        b.RequestHandlerClass = ProfileHandler
        b.profile, b.failed = "b", False
        worker = threading.Thread(target=a.serve_forever)
        worker.start()
        try:
            print(f"A: http://127.0.0.1:{a.server_port}/v1  HOLD", flush=True)
            print(f"B: http://127.0.0.1:{b.server_port}/v1  {b.marker}", flush=True)
            b.serve_forever()
        finally:
            a.release.set()
            a.shutdown()
            worker.join()
        raise SystemExit(0 if a.passed and b.passed and not (a.failed or b.failed) else 1)
