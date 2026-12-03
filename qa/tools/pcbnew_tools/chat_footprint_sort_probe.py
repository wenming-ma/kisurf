"""Check the published Chat sort example on a disposable PIC programmer board."""

import argparse
from http.server import ThreadingHTTPServer
import json
from pathlib import Path
import tempfile
import uuid

from next_action_supersession_probe import Handler


class SortHandler(Handler):
    def assistant_message(self, request):
        server = self.server
        messages = request["messages"]

        def stop(text):
            print(text, flush=True)
            return {"role": "assistant", "content": text}

        def call(suffix, name, args):
            return {"role": "assistant", "tool_calls": [
                {"id": server.marker + suffix, "type": "function",
                 "function": {"name": name, "arguments": json.dumps(args)}}]}

        def result(suffix):
            return next((json.loads(m["content"])["result"] for m in reversed(messages)
                         if m.get("tool_call_id") == server.marker + suffix), None)

        if not server.lockfile.is_file() or not any(
                m["role"] == "user" and server.marker in str(m.get("content")) for m in messages):
            return stop("Waiting for the temporary board and its unique Chat prompt.")
        done = result("_sort")
        if done is not None:
            server.passed = done.get("ok") is True and done.get("board_changed") is True
            return stop("Sorted the staging row." if server.passed else
                        f"Sort failed: {done.get('error_code')}: {done.get('message')}")
        summary = result("_summary")
        if summary is None:
            return call("_summary", "kisurf_query_board_summary", {})
        counts = summary.get("payload", {}).get("summary", {})
        if [counts.get(k) for k in ("footprints", "track_segments", "vias")] != [63, 370, 6]:
            return stop("Unexpected board inventory; refusing to move footprints.")
        examples = [e for t in request["tools"] if t["function"]["name"] == "kisurf_run_script"
                    for e in t["function"]["parameters"].get("examples", [])
                    if e.get("metadata", {}).get("script_id") == "sort-footprints"]
        if len(examples) != 1:
            return stop("The wire tool schema does not contain exactly one sorting example.")
        if server.issued:
            return stop("Missing sort receipt; not issuing a second mutation.")
        server.issued = True
        print("Calling the exact sorting example received in tools[].", flush=True)
        return call("_sort", "kisurf_run_script", examples[0])


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("board", type=Path)
    parser.add_argument("--port", type=int, default=55608)
    args = parser.parse_args()
    board = args.board.resolve(strict=True)
    if board.name != "pic_programmer.kicad_pcb" or not board.is_relative_to(
            Path(tempfile.gettempdir()).resolve()):
        parser.error("expected a temporary pic_programmer board copy")
    with ThreadingHTTPServer(("127.0.0.1", args.port), SortHandler) as probe:
        probe.marker = "SORT-QA-" + uuid.uuid4().hex[:10]
        probe.lockfile = board.with_name("~" + board.name + ".lck")
        probe.passed = probe.issued = False
        print(f"http://127.0.0.1:{probe.server_port}/v1  Chat prompt: {probe.marker}", flush=True)
        probe.serve_forever()
        raise SystemExit(0 if probe.passed else 1)
