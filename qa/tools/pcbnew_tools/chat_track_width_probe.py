"""Local Chat regression: rejected property patch, then change only F.Cu widths on a marked PIC copy."""

import argparse
from pathlib import Path
import shutil
import subprocess
import tempfile

from chat_native_undo_probe import Probe, load_fixture, pcbnew, require


class WidthProbe(Probe):
    expect_invalid = False

    @property
    def check_prompt(self):
        return "WIDTH " + self.marker

    def check_receipt(self, receipt):
        if self.expect_invalid:
            require(receipt.get("ok") is False and receipt.get("board_changed") is not True
                    and receipt.get("error_code") == "invalid_arguments"
                    and all(s in receipt["message"] for s in ("track_segment", "line_width")),
                    "Expected a factual invalid-property receipt without mutation")
            self.expect_invalid = False
        else:
            super().check_receipt(receipt)

    def exercise(self):
        yield from self.verify_board()
        base = pcbnew.LoadBoard(str(self.board.parent / "baseline" / self.board.name))
        top = {t.m_Uuid.AsString(): t.GetWidth() for t in base.GetTracks()
               if t.Type() == pcbnew.PCB_TRACE_T and t.GetLayer() == pcbnew.F_Cu}
        require(top and all(width != 222000 for width in top.values()), "Unexpected baseline widths")
        uid = next(iter(top))
        self.expect_invalid = True
        yield "kisurf_run_script", {"script": f"session.set_item_properties(handle={uid!r}, "
                                     "typed_props={'width':222000,'line_width':3})"}
        row = yield from self.query(uid)
        require(row["geometry"]["width"] == top[uid], "Rejected patch changed the board")
        scope = {"type": "track_segment", "layer": "F.Cu", "max_items": 1000}
        guard = {"handle": self.guard}
        script = (f"r = session.query_items(filter={guard!r})['items']\n"
                  f"assert len(r) == 1 and r[0]['value'] == {self.marker!r}\n"
                  f"rows = session.query_items(filter={scope!r})['items']\n"
                  f"assert len(rows) == {len(top)} and all(t['layer'] == 'F.Cu' for t in rows)\n"
                  "for t in rows:\n"
                  "    session.set_item_properties(handle=t['handle'], typed_props={'width':222000})")
        result = yield "kisurf_run_script", {
            "queries": [{"kind": "query.items", "filter": f} for f in (guard, scope)], "script": script}
        require(result.get("board_changed") is True, "Valid width edit did not report a mutation")
        row = yield from self.query(uid)
        require(row["geometry"]["width"] == 222000, "Fresh query returned the old width")
        self.passed = True
        return f"PASS: invalid patch refused; edited {len(top)} F.Cu segments; fresh read matched."


def verify_saved(path, cli):
    load_fixture(path)
    base = path.parent / "baseline" / path.name
    with tempfile.TemporaryDirectory(prefix="kisurf-width-control-") as directory:
        expected = Path(directory) / path.name
        shutil.copy2(base.with_suffix(".kicad_pro"), expected.with_suffix(".kicad_pro"))
        board = pcbnew.LoadBoard(str(base))
        tracks = [item for item in board.GetTracks()
                  if item.Type() == pcbnew.PCB_TRACE_T and item.GetLayer() == pcbnew.F_Cu]
        require(len(tracks) == 65 and all(t.GetWidth() != 222000 for t in tracks), "Wrong baseline")
        for track in tracks:
            track.SetWidth(222000)
        require(pcbnew.SaveBoard(str(expected), board), "Failed to save control")
        subprocess.run([str(cli), "pcb", "upgrade", "--force", str(expected)], check=True)
        require(path.read_bytes() == expected.read_bytes(), "Saved PCB differs from independent control")
        print("PASS: only the expected 65 track widths changed; entire PCB matches.")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--port", type=int, default=55608)
    mode = parser.add_mutually_exclusive_group()
    mode.add_argument("--resume", type=Path)
    mode.add_argument("--verify", type=Path, help="Verify the GUI-saved copy against an independent native edit")
    parser.add_argument("--cli", type=Path, help="kicad-cli built alongside the editor (for --verify)")
    args = parser.parse_args()
    if args.verify or args.cli:
        if not (args.verify and args.cli):
            parser.error("--verify and --cli must be used together")
        verify_saved(args.verify.resolve(strict=True), args.cli.resolve(strict=True))
        raise SystemExit(0)
    with WidthProbe(args.port, "width", args.resume) as probe:
        print(f"Board: {probe.board}\nInspect: INSPECT {probe.marker}\nEdit: {probe.check_prompt}", flush=True)
        probe.serve_forever()
        raise SystemExit(0 if probe.passed else 1)
