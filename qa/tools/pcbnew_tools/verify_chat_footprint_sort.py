"""Verify saved PIC programmer boards after Chat sorting and optional native Undo.

Run with KiCad's Python and a kicad-cli from the same build as the editor.
"""

import argparse
import csv
import filecmp
import shutil
import subprocess
import tempfile
from decimal import Decimal
from pathlib import Path

import pcbnew


def read_positions(path):
    with open(path, newline="", encoding="utf-8-sig") as stream:
        rows = list(csv.DictReader(stream))
    positions = {row["Ref"]: row for row in rows}
    if len(rows) != len(positions):
        raise ValueError("Expected unique footprint references")
    return positions


def check_positions_and_build_control(control, before, after, undo_last=False):
    board = pcbnew.LoadBoard(str(control))
    footprints = {f.GetReference(): f for f in board.GetFootprints()}
    if len(footprints) != 63 or footprints.keys() != before.keys() or before.keys() != after.keys():
        raise ValueError("Expected all 63 original PIC programmer references in both exports")
    boxes = {ref: f.GetBoundingBox(False) for ref, f in footprints.items()}
    ordered = sorted(boxes, key=lambda ref: (boxes[ref].GetWidth() * boxes[ref].GetHeight(), ref))
    left = min(box.GetX() for box in boxes.values())
    top = min(box.GetY() for box in boxes.values())
    for ref in ordered:
        orig, saved, box = before[ref], after[ref], boxes[ref]
        if any(orig[k] != saved[k] for k in ("Val", "Package", "Rot", "Side")):
            raise ValueError(f"{ref}: value, package, rotation or side changed")
        dx = (Decimal(saved["PosX"]) - Decimal(orig["PosX"])) * 1_000_000
        dy = (Decimal(orig["PosY"]) - Decimal(saved["PosY"])) * 1_000_000
        if (box.GetX() + dx, box.GetY() + dy) != (left, top):
            raise ValueError(f"{ref}: translated box is not at expected ({left}, {top}) nm")
        if not undo_last or ref != ordered[-1]:
            footprints[ref].Move(pcbnew.VECTOR2I(left - box.GetX(), top - box.GetY()))
        left += box.GetWidth() + 1_000_000
    if not pcbnew.SaveBoard(str(control), board):
        raise ValueError("Could not save the independent native translation control")
    return ordered[-1]


def verify(original, sorted_board, cli, undone=None, undo_last=False):
    with tempfile.TemporaryDirectory(prefix="kisurf-sort-check-") as folder:
        tmp = Path(folder)

        def export(board, name):
            path = tmp / name
            subprocess.run([str(cli), "pcb", "export", "pos", "--format", "csv",
                            "--units", "mm", "--side", "both", "-o", str(path), str(board)], check=True)
            return read_positions(path)

        def copy_original(subdir):
            folder = tmp / subdir
            folder.mkdir()
            control = folder / original.name
            shutil.copy2(original, control)
            project = original.with_suffix(".kicad_pro")
            if project.exists():
                shutil.copy2(project, control.with_suffix(".kicad_pro"))
            return control

        def normalize(control):
            subprocess.run([str(cli), "pcb", "upgrade", "--force", str(control)], check=True)

        control = copy_original("translations")
        before, after = export(original, "before.csv"), export(sorted_board, "sorted.csv")
        check_positions_and_build_control(control, before, after)
        print("PASS: 63 physical boxes sorted, top-aligned, exact 1 mm gaps; "
              "references, values, packages, rotations and sides unchanged.")
        normalize(control)
        if not filecmp.cmp(control, sorted_board, shallow=False):
            raise ValueError("Positions passed, but the saved board differs from the translation-only control")
        print("PASS: the complete sorted board matches the translation-only native control byte for byte.")
        if undone is not None:
            control = copy_original("undo")
            expected = "all footprints restored"
            if undo_last:
                ref = check_positions_and_build_control(control, before, after, undo_last=True)
                expected = f"only the last sorted footprint ({ref}) restored"
            normalize(control)
            if not filecmp.cmp(control, undone, shallow=False):
                raise ValueError(f"Undo did not match the native control: expected {expected}")
            print(f"PASS: {expected}; entire board after Undo matches the native control byte for byte.")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("original_board", type=Path)
    parser.add_argument("sorted_board", type=Path)
    parser.add_argument("--cli", type=Path, required=True)
    parser.add_argument("--undone", type=Path, help="Separately saved board after undoing the sort")
    parser.add_argument("--undo-last-translation", action="store_true",
                        help="Expect one native Undo after individual moves issued in sorted order")
    args = parser.parse_args()
    if args.undo_last_translation and not args.undone:
        parser.error("--undo-last-translation requires --undone")
    verify(args.original_board, args.sorted_board, args.cli, args.undone, args.undo_last_translation)
