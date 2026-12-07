"""Optional cleartext equivalence check against the original ARE Boolean circuits."""
import argparse
import csv
from pathlib import Path
import subprocess
import sys

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "programs"))
from reference import DISTINCT_OFFSET, SELECTION_OFFSETS, fixture


def bits(value, width):
    return "".join(str((value >> i) & 1) for i in range(width))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--checker", required=True, type=Path)
    parser.add_argument("--output", required=True, type=Path)
    args = parser.parse_args()
    records = []
    for n in (4, 8, 16, 32):
        for workload, d in (("selection", 4), ("selection", 8), ("distinct", 0)):
            rows, expected = fixture(workload, n, d)
            if workload == "selection":
                definition = "".join(str(x) for row in rows for x in row)
                definition += "".join(bits(SELECTION_OFFSETS[j % len(SELECTION_OFFSETS)], 8)
                                      for j in range(d))
            else:
                definition = "".join(bits(row[0], 8) for row in rows) + bits(DISTINCT_OFFSET, 8)
            completed = subprocess.run([args.checker.resolve(), workload, str(n), str(d)],
                                       input=definition, text=True, capture_output=True, check=True)
            raw = int(completed.stdout)
            # ARE computes (count - 1) plus the unsigned two's-complement byte.
            interpreted = raw if d else raw + 1 - ((1 << 8) if DISTINCT_OFFSET < 0 else 0)
            records.append(dict(workload=workload, clients=n, candidates=d or "",
                                are_raw=raw, are_interpreted=interpreted, expected=expected,
                                passed=int(interpreted == expected)))
    args.output.parent.mkdir(parents=True, exist_ok=True)
    with args.output.open("x", newline="") as stream:
        writer = csv.DictWriter(stream, fieldnames=list(records[0]), lineterminator="\n")
        writer.writeheader()
        writer.writerows(records)
    if not all(row["passed"] for row in records):
        raise SystemExit("ARE circuit output mismatch")
    print(f"Matched all {len(records)} ARE circuit outputs")


if __name__ == "__main__":
    main()
