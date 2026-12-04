"""Verify a Chat query/edit/read on a disposable copy of the StickHub project."""

import argparse
from pathlib import Path
import shutil
import subprocess
import tempfile
import uuid

from chat_native_undo_probe import Probe, pcbnew, require


def fixture_arcs(board):
    arcs = sorted((t for t in board.GetTracks() if t.Type() == pcbnew.PCB_ARC_T),
                  key=lambda t: t.m_Uuid.AsString())
    require(len(arcs) == 180, "Unexpected StickHub arc inventory")
    return arcs


class ArcProbe(Probe):
    def open_fixture(self, resume):
        source = Path(__file__).resolve().parents[3] / "demos" / "stickhub"
        self.board = Path(tempfile.mkdtemp(prefix="kisurf-stickhub-arc-")) / "StickHub.kicad_pcb"
        self.marker = "ARC-QA-" + uuid.uuid4().hex
        board = pcbnew.LoadBoard(str(source / self.board.name))
        guard = next(iter(board.GetFootprints()))
        guard.SetValue(self.marker)
        self.guard = guard.m_Uuid.AsString()
        self.uid = fixture_arcs(board)[0].m_Uuid.AsString()
        require(pcbnew.SaveBoard(str(self.board), board), "Failed to save marked fixture")
        shutil.copy2(source / "StickHub.kicad_pro", self.board.with_suffix(".kicad_pro"))
        (self.board.parent / "baseline").mkdir()
        shutil.copy2(self.board, self.board.parent / "baseline" / self.board.name)

    @property
    def check_prompt(self):
        return "BEND " + self.marker

    def inspect(self):
        guard = yield from self.query(self.guard)
        require(guard and guard["value"] == self.marker, "Wrong project")
        result = yield "kisurf_query_board_summary", {}
        require(result["payload"]["summary"]["track_arcs"] == 180, "Incorrect arc count")
        row = yield from self.query(self.uid)
        require(row and row["type"] == "track_arc", "Arc was classified as a straight track")
        self.geometry = row["geometry"]
        self.ready = True
        return "READY: 180 copper arcs; target midpoint observed."

    def exercise(self):
        guard = {"handle": self.guard}
        target = {"handle": self.uid}
        script = (f"guard = session.query_items(filter={guard!r})['items'][0]\n"
                  f"assert guard['value'] == {self.marker!r}\n"
                  f"arc = session.query_items(filter={target!r})['items'][0]\n"
                  "assert arc['type'] == 'track_arc'\n"
                  "m = arc['geometry']['mid']\n"
                  "session.update_item_geometry(handle=arc['handle'], "
                  "geometry_patch={'mid':{'x':m['x']+8000,'y':m['y']+3000}})")
        result = yield "kisurf_run_script", {"script": script, "queries": [
            {"kind": "query.items", "filter": f} for f in (guard, target)]}
        require(result.get("board_changed") is True, "Edit not applied")
        row = yield from self.query(self.uid)
        mid = self.geometry["mid"]
        expected = dict(self.geometry, mid={"x": mid["x"] + 8000, "y": mid["y"] + 3000})
        require(row["type"] == "track_arc" and row["geometry"] == expected, "Readback differs")
        self.passed = True
        return "PASS: the copper arc midpoint changed; width and both endpoints stayed fixed."


def verify(path, cli):
    require(path.name == "StickHub.kicad_pcb" and path.parent.name.startswith("kisurf-stickhub-arc-")
            and path.parent.parent == Path(tempfile.gettempdir()).resolve(), "Not a probe fixture")
    board = pcbnew.LoadBoard(str(path.parent / "baseline" / path.name))
    arc = fixture_arcs(board)[0]
    arc.SetMid(arc.GetMid() + pcbnew.VECTOR2I(8000, 3000))
    with tempfile.TemporaryDirectory() as folder:
        control = Path(folder) / path.name
        shutil.copy2(path.with_suffix(".kicad_pro"), control.with_suffix(".kicad_pro"))
        require(pcbnew.SaveBoard(str(control), board), "Failed to write native control")
        subprocess.run([str(cli), "pcb", "upgrade", "--force", str(control)], check=True)
        require(control.read_bytes() == path.read_bytes(), "GUI save differs from native control")
    print("PASS: saved PCB byte-identical to independent single-arc edit.")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--verify", type=Path)
    parser.add_argument("--cli", type=Path)
    parser.add_argument("--port", type=int, default=55608)
    args = parser.parse_args()
    if args.verify or args.cli:
        if not (args.verify and args.cli):
            parser.error("--verify and --cli are required together")
        verify(args.verify.resolve(strict=True), args.cli.resolve(strict=True))
    else:
        with ArcProbe(args.port, "arc") as probe:
            print(f"Board: {probe.board}\nURL: http://127.0.0.1:{probe.server_port}/v1\n"
                  f"Inspect: INSPECT {probe.marker}\nEdit: {probe.check_prompt}", flush=True)
            probe.serve_forever()
            raise SystemExit(0 if probe.passed else 1)
