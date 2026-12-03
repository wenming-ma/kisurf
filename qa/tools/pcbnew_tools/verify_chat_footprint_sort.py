"""Check saved placement CSVs against physical boxes from the unmodified board.

Run with KiCad's Python. Export both CSVs using kicad-cli pcb export pos
--side both --units mm --format csv (no drill origin, no bottom X negation).
"""

import argparse
import csv
from decimal import Decimal

import pcbnew


def read_positions(path):
    with open(path, newline="", encoding="utf-8-sig") as stream:
        rows = list(csv.DictReader(stream))
    positions = {row["Ref"]: row for row in rows}
    if len(rows) != len(positions):
        raise ValueError("Expected unique footprint references")
    return positions


def verify(original_board, before_csv, after_csv):
    board = pcbnew.LoadBoard(original_board)
    before, after = read_positions(before_csv), read_positions(after_csv)
    footprints = list(board.GetFootprints())
    if len(footprints) != 63 or {f.GetReference() for f in footprints} != before.keys() or before.keys() != after.keys():
        raise ValueError("Expected all 63 original PIC programmer references in both exports")
    boxes = {f.GetReference(): f.GetBoundingBox(False) for f in footprints}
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
        left += box.GetWidth() + 1_000_000
    print(f"PASS: {len(ordered)} physical boxes sorted, top-aligned, exact 1 mm gaps; "
          "references, values, packages, rotations and sides unchanged.")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("original_board")
    parser.add_argument("before_csv")
    parser.add_argument("after_csv")
    args = parser.parse_args()
    verify(args.original_board, args.before_csv, args.after_csv)
