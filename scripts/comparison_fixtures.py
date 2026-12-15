"""Generate shared synthetic comparison fixtures."""
import argparse
import os
from pathlib import Path
from random import SystemRandom

from fixtures.comparison import Fixture, WORKLOADS, fixture_path, generate
from fixtures.noise import lcb_word_bits


def main():
    parser = argparse.ArgumentParser(description="Generate shared synthetic ARE, Semi2k and TFHE-rs fixtures.")
    parser.add_argument("--out", type=Path, required=True, help="private fixture directory")
    parser.add_argument("--reuse", action="store_true", help="keep matching fixtures and create missing ones")
    parser.add_argument("--workloads", nargs="+", choices=WORKLOADS, default=WORKLOADS)
    parser.add_argument("--clients", nargs="+", type=int, default=[8, 16, 32, 64, 128])
    parser.add_argument("--candidates", nargs="+", type=int, default=[8])
    parser.add_argument("--lcb-dimension", type=int, default=2)
    parser.add_argument("--bit-width", type=int, default=8, help="unsigned input width for Gaussian sum and LCB")
    parser.add_argument("--repetitions", type=int, default=3)
    parser.add_argument("--noise-owner", type=int, default=0)
    args = parser.parse_args()
    if min(args.clients) < 2 or not 0 <= args.noise_owner < min(args.clients):
        parser.error("use at least two clients and an existing noise owner")
    if "distinct" in args.workloads and any(n & (n - 1) for n in args.clients):
        parser.error("ARE distinct uses a power-of-two client count")
    if args.repetitions < 1 or any(not 2 <= d <= 256 for d in args.candidates):
        parser.error("use positive repetitions and between 2 and 256 selection candidates")
    if not 1 <= args.bit_width <= 30 or args.lcb_dimension < 1:
        parser.error("use a bit width from 1 to 30 and a positive LCB dimension")
    dimensions = {"selection": args.candidates, "distinct": [0], "gausssum": [0], "lcb": [args.lcb_dimension]}
    try:
        os.umask(0o077)
        args.out.mkdir(mode=0o700, parents=True, exist_ok=args.reuse)
        rng = SystemRandom()
        for workload in dict.fromkeys(args.workloads):
            bit_width = args.bit_width if workload in ("gausssum", "lcb") else 8
            for n in dict.fromkeys(args.clients):
                for d in dict.fromkeys(dimensions[workload]):
                    for rep in range(1, args.repetitions + 1):
                        path = fixture_path(args.out, workload, n, d, rep)
                        if args.reuse and path.exists():
                            saved = Fixture.read(path)
                            parameters = (saved.workload, len(saved.rows), saved.dimension, saved.noise_owner, saved.bit_width)
                            if parameters != (workload, n, d, args.noise_owner, bit_width):
                                raise ValueError(f"{path}: existing fixture parameters differ")
                            if workload == "lcb":
                                bits = lcb_word_bits(n, d + d * d, bit_width)
                                if saved.legacy_lcb or saved.lcb_bits != bits:
                                    raise ValueError(f"{path}: existing LCB mechanism or release width differs")
                        else:
                            generate(workload, n, d, args.noise_owner, rng, bit_width).write(path)
                        print(path)
    except (OSError, ValueError) as error:
        parser.exit(1, f"{error}\n")


if __name__ == "__main__":
    main()
