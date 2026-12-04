"""Loopback Chat edits and native Undo on a marked PIC demo copy. Run with KiCad Python."""

import argparse
from http.server import ThreadingHTTPServer
import json
from pathlib import Path
import shutil
import tempfile
from threading import Lock
import uuid

import pcbnew

from next_action_supersession_probe import Handler


def require(condition, message):
    if not condition:
        raise ValueError(message)


def prepare(marker):
    src = Path(__file__).resolve().parents[3] / "demos" / "pic_programmer"
    folder = Path(tempfile.mkdtemp(prefix="kisurf-chat-undo-"))
    path = folder / "pic_programmer.kicad_pcb"
    shutil.copy2(src / "pic_programmer.kicad_pro", path.with_suffix(".kicad_pro"))
    board = pcbnew.LoadBoard(str(src / path.name))
    fp = board.FindFootprintByReference("U3")
    guard = board.FindFootprintByReference("R1")
    require(fp and guard and len(list(fp.Pads())) == 4, "Unexpected PIC demo")
    fp.SetValue(marker)
    guard.SetValue(marker)
    require(pcbnew.SaveBoard(str(path), board), "Could not save test fixture")
    baseline = folder / "baseline"
    baseline.mkdir()
    shutil.copy2(path, baseline / path.name)
    shutil.copy2(path.with_suffix(".kicad_pro"), baseline / "pic_programmer.kicad_pro")
    return path


def load_fixture(path):
    path = path.resolve(strict=True)
    require(path.name == "pic_programmer.kicad_pcb" and path.parent.parent == Path(tempfile.gettempdir()).resolve()
            and path.parent.name.startswith("kisurf-chat-undo-"), "Not a disposable probe board")
    # The editor being tested can write a newer format than the installed Python reader.
    board = pcbnew.LoadBoard(str((path.parent / "baseline" / path.name).resolve(strict=True)))
    fp, guard = (board.FindFootprintByReference(ref) for ref in ("U3", "R1"))
    require(fp and guard and len(list(fp.Pads())) == 4, "Incomplete fixture")
    marker = guard.GetValue()
    require(marker == fp.GetValue() and marker.startswith("UNDO-QA-")
            and uuid.UUID(hex=marker[8:]).hex == marker[8:], "Missing matching fixture markers")
    return marker, fp.m_Uuid.AsString(), guard.m_Uuid.AsString(), {
        pad.m_Uuid.AsString(): (pad.GetNumber(), pad.GetNetname(), pad.GetPosition().x, pad.GetPosition().y)
        for pad in fp.Pads()}


class Probe(ThreadingHTTPServer):
    def open_fixture(self, resume):
        self.board = resume.resolve(strict=True) if resume else prepare("UNDO-QA-" + uuid.uuid4().hex)
        self.marker, self.fp, self.guard, self.pads = load_fixture(self.board)

    def __init__(self, port, target, resume=None):
        self.open_fixture(resume)
        super().__init__(("127.0.0.1", port), Handler)
        self.run_id = uuid.uuid4().hex
        self.target = target
        self.lock = Lock()
        self.ready = self.passed = False
        self.actions = self.pending = self.failure = None
        self.seq = 0

    def query(self, uid):
        result = yield "kisurf_query_items", {"filter": {"handle": uid}}
        payload = result["payload"]
        rows = payload["items"]
        require(payload["returned_count"] == len(rows) and len(rows) <= 1 and
                all(row["uuid"] == uid for row in rows), "UUID filter returned unexpected objects")
        return rows[0] if rows else None

    def verify_board(self):
        guard = yield from self.query(self.guard)
        require(guard and guard["reference"] == "R1" and guard["value"] == self.marker,
                "Editor is not on the marked temporary board")

    def inspect(self):
        yield from self.verify_board()
        result = yield "kisurf_query_board_summary", {}
        self.counts = result["payload"]["summary"]
        require([self.counts[k] for k in ("footprints", "pads", "vias", "track_segments")]
                == [63, 247, 6, 370], "Unexpected board inventory")
        self.before = {}
        for uid in [self.fp, *self.pads]:
            row = yield from self.query(uid)
            require(row is not None, "Missing original object " + uid)
            if uid == self.fp:
                require(row["reference"] == "U3" and row["value"] == self.marker, "Unexpected footprint")
            else:
                geom = row["geometry"]
                require((geom["number"], row["net"], geom["position"]["x"], geom["position"]["y"])
                        == self.pads[uid], "Wrong pad geometry or net: " + uid)
            self.before[uid] = self.facts(row)
        self.ready = True
        return "READY: inspected U3 and its four pads. No changes."

    @staticmethod
    def facts(row):
        return {k: row[k] for k in ("uuid", "type", "geometry", "layer", "net", "value", "reference")
                if k in row}

    def exercise(self):
        yield from self.verify_board()
        pin = next(uid for uid, data in self.pads.items() if data[0] == "2")
        moving = self.target == "move"
        removed = set()
        if moving:
            edit = f"session.move_items(handles={[self.fp]!r}, delta={{'x':1000000,'y':-500000}})"
        else:
            removed = set(self.before) if self.target == "footprint" else {pin}
            handles = [pin, self.fp] if self.target == "footprint" else [pin]
            edit = f"session.delete_items(handles={handles!r})"
        predicate = {"handle": self.fp}
        script = (f"owner = session.query_items(filter={predicate!r})['items']\n"
                  f"assert len(owner) == 1 and owner[0]['value'] == {self.marker!r}\n"
                  + edit)
        result = yield "kisurf_run_script", {"queries": [{"kind": "query.items", "filter": predicate}],
                                            "script": script}
        require(result.get("board_changed") is True, "No edit reported")
        after = (yield "kisurf_query_board_summary", {})["payload"]["summary"]
        expected = dict(self.counts)
        expected["items_total"] -= len(removed)
        expected["footprints"] -= int(self.fp in removed)
        expected["pads"] -= len(removed & self.pads.keys())
        require(after == expected, "Wrong inventory after the edit")
        for uid in self.before:
            row = yield from self.query(uid)
            require((row is None) == (uid in removed), "Wrong edit scope: " + uid)
            if moving:
                old = self.before[uid]["geometry"]["position"]
                require(row["geometry"]["position"] == {"x": old["x"] + 1000000, "y": old["y"] - 500000},
                        "Incorrect translation for " + uid)
        yield from self.verify_board()
        undo = yield "kisurf_undo", {}
        require(undo["payload"]["status"] == "undone", "Native Undo did not run")
        final = (yield "kisurf_query_board_summary", {})["payload"]["summary"]
        require(final == self.counts, "Undo did not restore the board inventory")
        for uid, before in self.before.items():
            row = yield from self.query(uid)
            require(row is not None and self.facts(row) == before, "Undo did not restore " + uid)
        self.passed = True
        return "PASS: one native Undo restored original identities, positions, nets and geometry."

    def response(self, messages):
        text = lambda value: {"role": "assistant", "content": value}
        with self.lock:
            if self.failure or self.passed:
                return text(self.failure or "Probe completed.")
            prompt = next((m["content"] for m in reversed(messages) if m["role"] == "user"
                           and isinstance(m.get("content"), str) and self.marker in m["content"]), "")
            if not prompt or not self.board.with_name("~" + self.board.name + ".lck").is_file():
                return text("Waiting for the disposable project and probe prompt.")
            try:
                if self.actions is None:
                    if "INSPECT " + self.marker in prompt and not self.ready:
                        self.actions = self.inspect()
                    elif self.check_prompt in prompt and self.ready:
                        self.actions = self.exercise()
                    else:
                        return text("No operation requested.")
                    name, args = next(self.actions)
                else:
                    reply = next((m for m in reversed(messages) if m.get("tool_call_id") == self.pending), None)
                    require(reply is not None, "Missing expected receipt; no repeat execution")
                    receipt = json.loads(reply["content"])["result"]
                    self.check_receipt(receipt)
                    name, args = self.actions.send(receipt)
                self.seq += 1
                self.pending = f"{self.run_id}-{self.seq}"
                print(f"{self.seq}: {name}", flush=True)
                return {"role": "assistant", "tool_calls": [{"id": self.pending, "type": "function",
                        "function": {"name": name, "arguments": json.dumps(args)}}]}
            except StopIteration as done:
                self.actions = self.pending = None
                print(done.value, flush=True)
                return text(done.value)
            except (ValueError, KeyError, TypeError) as error:
                self.failure = "FAIL: " + str(error)
                print(self.failure, flush=True)
                return text(self.failure)

    @property
    def check_prompt(self):
        return ("MOVE " if self.target == "move" else "CHECK ") + self.marker

    def check_receipt(self, receipt):
        require(receipt.get("ok") is True, f"{receipt.get('error_code')}: {receipt.get('message')}")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--target", choices=("move", "footprint", "pad"), required=True)
    parser.add_argument("--port", type=int, default=55608)
    parser.add_argument("--resume", type=Path, help="Reopen this probe's marked temporary board without modifying it")
    args = parser.parse_args()
    with Probe(args.port, args.target, args.resume) as probe:
        print(f"Board: {probe.board}\nURL: http://127.0.0.1:{probe.server_port}/v1\n"
              f"Read-only: INSPECT {probe.marker}\n{probe.target} test and undo: {probe.check_prompt}", flush=True)
        probe.serve_forever()
        raise SystemExit(0 if probe.passed else 1)
