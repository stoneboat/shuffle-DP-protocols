import argparse
from pathlib import Path
import sys

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "scripts"))
from discrete_noise import lcb_word_bits


def main():
    parser = argparse.ArgumentParser(description="Write owner files for the four synthetic ARE benchmarks.")
    parser.add_argument("--out", type=Path, required=True)
    parser.add_argument("--clients", type=int, nargs="+", required=True)
    parser.add_argument("--noise-owner", type=int, required=True,
                        help="Noise holder for non-LCB workloads, including the Gaussian constant wire")
    parser.add_argument("--k", type=int, default=8)
    parser.add_argument("--dimension", type=int, default=2)
    parser.add_argument("--noise-bits", type=int, default=8)
    args = parser.parse_args()
    if not (1 <= args.k <= 30 and 1 <= args.noise_bits <= 30 and args.dimension >= 2):
        parser.error("Use 1 to 30 bits for data and noise and a dimension of at least 2")
    for n in args.clients:
        if n < 2 or n & (n - 1):
            parser.error("Distinct counting requires a power-of-two client count of at least 2")
        if not 0 <= args.noise_owner < n:
            parser.error("The noise owner must be a client ID in every requested run")

    args.out.mkdir(parents=True, exist_ok=True)
    coordinates = args.dimension + args.dimension ** 2
    for n in args.clients:
        max_sum = n * ((1 << args.k) - 1)
        gaussian_noise_width = max(args.noise_bits, max_sum.bit_length() + 1)
        layouts = {
            "gausssum": (args.k, gaussian_noise_width + 1),
            "select": (args.dimension, args.dimension * args.noise_bits),
            "distinct": (args.k, args.noise_bits),
            "lcb": (args.k * coordinates, lcb_word_bits(n, coordinates, args.k) * coordinates),
        }
        for circuit, (bits_per_client, extra_bits) in layouts.items():
            owners = [str(client) for client in range(n) for _ in range(bits_per_client)]
            if circuit == "lcb":
                owners.extend(str(client) for client in range(n) for _ in range(extra_bits))
            else:
                owners.extend([str(args.noise_owner)] * extra_bits)
            path = args.out / f"{circuit}-{n}.txt"
            path.write_text(" ".join(owners) + "\n", encoding="ascii")
            print(f"{path}: {len(owners)} wires")


if __name__ == "__main__":
    main()
