"""Loopback Chat CRUD on a disposable copy of the video demo. See the root README."""

import argparse
import filecmp
import json
import shutil
import subprocess
import tempfile
import uuid
from http.server import ThreadingHTTPServer
from pathlib import Path

from next_action_supersession_probe import Handler


class Probe(ThreadingHTTPServer):
    def __init__(self, port):
        super().__init__(("127.0.0.1", port), Handler)
        self.marker = "ARRAY-QA-" + uuid.uuid4().hex[:10]
        self.step = 0
        self.passed = False
        self.ids = {}
        self.baseline = None

    def response(self, messages):
        stop = lambda text: {"role": "assistant", "content": text}
        if not any(m["role"] == "user" and self.marker in str(m.get("content")) for m in messages):
            return stop("Waiting for the fixture's unique test prompt.")

        def call(name, args):
            self.step += 1
            print(f"{self.step}: {name}", flush=True)
            return {"role": "assistant", "tool_calls": [
                {"id": f"{self.marker}_{self.step}", "type": "function",
                 "function": {"name": name, "arguments": json.dumps(args)}}]}

        if self.step == 0:
            return call("kisurf_query_board_summary", {})
        if self.passed:
            return stop("Array test complete.")
        reply = next((m for m in reversed(messages)
                      if m.get("tool_call_id") == f"{self.marker}_{self.step}"), None)
        if reply is None:
            return stop("No matching tool result; stopping.")
        result = json.loads(reply["content"])["result"]
        if not result["ok"]:
            print(result["error_code"], result["message"], flush=True)
            return stop("Tool failed; stopping.")
        payload = result["payload"].get("preview", result["payload"])
        area = {"type": "via", "bbox": {"x": 9000000, "y": 9000000, "width": 7000000, "height": 7000000}}
        read = lambda: call("kisurf_query_items", {"filter": area})
        script = lambda text: call("kisurf_run_script", {"script": text})
        try:
            if self.step == 1:
                self.baseline = payload["summary"]
                if (self.baseline["vias"], self.baseline["track_segments"]) != (808, 7932):
                    return stop("Not the expected unchanged video fixture.")
                return read()
            if self.step == 2:
                if payload["items"] or payload["returned_count"] != 0:
                    return stop("The test area is not empty.")
                return script("for x in range(3):\n    for y in range(3):\n"
                              "        session.create_via(position={'x':10000000+x*2000000,"
                              "'y':10000000+y*2000000}, net='GND', diameter=600000, drill=300000,"
                              f" alias=f'{self.marker}-{{x}}-{{y}}')")
            if self.step in (3, 5, 7):
                return read()
            if self.step in (4, 6):
                expected = {f"{self.marker}-{x}-{y}": (10000000+x*2000000+(500000 if self.step == 6 else 0),
                                                       10000000+y*2000000) for x in range(3) for y in range(3)}
                items = payload["items"]
                positions = {i["alias"]: (i["geometry"]["position"]["x"], i["geometry"]["position"]["y"])
                             for i in items if i["type"] == "via" and i["net"] == "GND"}
                ids = {i["alias"]: i["uuid"] for i in items}
                if len(items) != 9 or positions != expected or len(set(ids.values())) != 9:
                    return stop("The observed array differs from the expected geometry.")
                if self.step == 4:
                    self.ids = ids
                    return script(f"session.move_items(handles={list(ids.values())!r}, delta={{'x':500000,'y':0}})")
                if self.ids != ids:
                    return stop("Identity changed; refusing to delete.")
                return script(f"session.delete_items(handles={list(ids.values())!r})")
            if self.step == 8 and payload["items"] == [] and payload["returned_count"] == 0:
                return call("kisurf_query_board_summary", {})
            if self.step == 9 and payload["summary"] == self.baseline:
                self.passed = True
                print("PASS: 9 distinct vias created, moved, removed; original counts restored.", flush=True)
                return stop("Verified the 3x3 via array, move, deletion and restored board counts.")
        except (KeyError, TypeError, ValueError) as error:
            print(f"Invalid tool result at step {self.step}: {error}", flush=True)
        return stop("Unexpected result; stopping.")


def verify_saved(saved, cli):
    fixture = Path(__file__).resolve().parents[3] / "demos" / "video" / "video.kicad_pcb"
    with tempfile.TemporaryDirectory(prefix="kisurf-array-control-") as folder:
        control = Path(folder) / fixture.name
        shutil.copy2(fixture, control)
        shutil.copy2(fixture.with_suffix(".kicad_pro"), control.with_suffix(".kicad_pro"))
        # Match the editor's single save. A second save can reorder segments.
        subprocess.run([str(cli), "pcb", "upgrade", "--force", str(control)], check=True)
        if not filecmp.cmp(control, saved, shallow=False):
            raise SystemExit("FAIL: saved board differs from the untouched, once-saved video fixture.")
    print("PASS: complete GUI-saved board matches the independent control byte for byte.")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--port", type=int, default=55573)
    parser.add_argument("--verify", type=Path, help="Compare the board saved after CRUD to the video fixture")
    parser.add_argument("--cli", type=Path, help="kicad-cli from the same build as the editor")
    args = parser.parse_args()
    if args.verify or args.cli:
        if not (args.verify and args.cli):
            parser.error("--verify and --cli must be used together")
        verify_saved(args.verify.resolve(strict=True), args.cli.resolve(strict=True))
        raise SystemExit(0)
    with Probe(args.port) as probe:
        print(f"http://127.0.0.1:{probe.server_port}/v1  Chat prompt: {probe.marker}", flush=True)
        probe.serve_forever()
        raise SystemExit(0 if probe.passed else 1)
