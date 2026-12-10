import argparse
from dataclasses import dataclass
import math
import os
from pathlib import Path
from random import SystemRandom
import sys
import tempfile
from typing import Union

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "src/mpc-baseline/programs"))
from reference import gaussian_sum, noisy_prefixes


FORMAT = "are-comparison-v1"
WORKLOADS = ("selection", "distinct", "gausssum", "lcb")


def fixture_path(root, workload, clients, dimension, repetition):
    size = f"n{clients}-d{dimension}" if workload in ("selection", "lcb") else f"n{clients}"
    return root / f"{workload}-{size}-r{repetition:02d}.txt"


def expected_release(workload, rows, noise, bit_width=8):
    if workload == "selection":
        scores = [sum(votes) + offset for votes, offset in zip(zip(*rows), noise)]
        return max(range(len(scores)), key=scores.__getitem__)
    if workload == "distinct":
        return len({row[0] for row in rows}) + noise[0]
    if workload == "gausssum":
        return gaussian_sum([row[0] for row in rows], noise[0], bit_width)
    width = len(rows[0])
    return noisy_prefixes(rows, [noise[i:i + width] for i in range(0, len(noise), width)])


@dataclass
class Fixture:
    workload: str
    dimension: int
    noise_owner: int
    rows: list
    noise: list
    expected: Union[int, list]
    bit_width: int = 8

    @classmethod
    def read(cls, path):
        try:
            version, header, noise_line, *data = path.read_text(encoding="ascii").splitlines()
            workload, n, d, owner_id, *release = header.split()
            clients, dimension, owner = map(int, (n, d, owner_id))
            bit_width = 8
            if workload in ("gausssum", "lcb"):
                width, *release = release
                bit_width = int(width)
            if not 1 <= bit_width <= 30:
                raise ValueError("invalid input bit width")
            if workload == "lcb":
                expected = list(map(int, release))
            else:
                scalar, = release
                expected = int(scalar)
            rows = [list(map(int, line.split())) for line in data]
            noise = list(map(int, noise_line.split()))
            if version != FORMAT or workload not in WORKLOADS:
                raise ValueError("unsupported fixture version or workload")
            if clients < 2 or clients != len(rows) or not 0 <= owner < clients:
                raise ValueError("inconsistent client count or noise owner")
            if workload == "selection":
                if not 2 <= dimension <= 256 or any(len(row) != dimension for row in rows):
                    raise ValueError("inconsistent selection dimensions")
                if any(bit not in (0, 1) for row in rows for bit in row):
                    raise ValueError("selection votes must be binary")
                if len(noise) != dimension or any(not 0 <= code <= 255 for code in noise):
                    raise ValueError("expected one unsigned byte of noise per candidate")
            else:
                max_value = (1 << bit_width) - 1
                if workload == "distinct" and clients & (clients - 1):
                    raise ValueError("ARE distinct requires a power-of-two client count")
                if workload == "lcb":
                    if dimension < 1:
                        raise ValueError("LCB dimension must be positive")
                    width = dimension + dimension * dimension
                else:
                    if dimension != 0:
                        raise ValueError("scalar inputs require dimension zero")
                    width = 1
                if any(len(row) != width or any(x < 0 or x > max_value for x in row) for row in rows):
                    raise ValueError("invalid data width or value")
                count = clients * width if workload == "lcb" else 1
                low, high = -(1 << (bit_width - 1)), max_value // 2
                if workload == "gausssum":
                    high = clients * max_value
                    low = -high
                if len(noise) != count or any(x < low or x > high for x in noise):
                    raise ValueError("invalid signed noise count or value")
            if expected_release(workload, rows, noise, bit_width) != expected:
                raise ValueError("expected release disagrees with the plaintext reference")
        except (OSError, ValueError) as error:
            raise ValueError(f"{path}: {error}") from error
        return cls(workload, dimension, owner, rows, noise, expected, bit_width)

    def write(self, path):
        release = self.expected if isinstance(self.expected, list) else [self.expected]
        width = [self.bit_width] if self.workload in ("gausssum", "lcb") else []
        with tempfile.NamedTemporaryFile(mode="w", dir=path.parent, encoding="ascii") as file:
            print(FORMAT, file=file)
            print(self.workload, len(self.rows), self.dimension, self.noise_owner, *width, *release, file=file)
            print(*self.noise, file=file)
            for row in self.rows:
                print(*row, file=file)
            file.flush()
            os.link(file.name, path)

    def write_are_inputs(self, directory):
        def bits(value, width):
            return "".join(str((value >> i) & 1) for i in range(width))

        owners = []
        gaussian = self.workload == "gausssum"
        noise_width = self.bit_width if self.workload == "lcb" else 8
        if gaussian:
            limit = len(self.rows) * ((1 << self.bit_width) - 1)
            noise_width = max(8, limit.bit_length() + 1)
        noise_bits = "".join(bits(value, noise_width) for value in self.noise)
        if gaussian:
            noise_bits += "1"
        data_width = 1 if self.workload == "selection" else self.bit_width
        for client, row in enumerate(self.rows):
            data = "".join(bits(value, data_width) for value in row)
            owners.extend([str(client)] * len(data))
            if self.workload == "lcb":
                start = client * len(data)
                local_noise = noise_bits[start:start + len(data)]
            else:
                local_noise = noise_bits if client == self.noise_owner else ""
            (directory / f"client-{client}.txt").write_text(data + local_noise + "\n", encoding="ascii")
        if self.workload == "lcb":
            owners *= 2
        else:
            owners.extend([str(self.noise_owner)] * len(noise_bits))
        path = directory / "owners.txt"
        path.write_text(" ".join(owners) + "\n", encoding="ascii")
        return path

    def decode_are_output(self, wire_order):
        if not wire_order or any(bit not in "01" for bit in wire_order):
            raise ValueError("invalid ARE output bits")

        def signed(bits):
            return int(bits[::-1], 2) - (int(bits[-1]) << len(bits))

        if self.workload == "lcb":
            width, remainder = divmod(len(wire_order), len(self.expected))
            if not width or remainder:
                raise ValueError("invalid ARE prefix output width")
            return [signed(wire_order[i:i + width]) for i in range(0, len(wire_order), width)]
        if self.workload == "distinct":
            return signed(wire_order) + 1
        return int(wire_order[::-1], 2)


def bernoulli_exp(rng, numerator, denominator):
    while numerator > denominator:
        if not bernoulli_exp(rng, 1, 1):
            return False
        numerator -= denominator
    bound = denominator
    accept = True
    while rng.randrange(bound) < numerator:
        accept = not accept
        bound += denominator
    return accept


def gaussian_noise(rng, clients, bit_width):
    sensitivity = (1 << bit_width) - 1
    target = sensitivity ** 2 * (5 + 14 * (clients - 1).bit_length())
    sigma = math.isqrt((target - 1) // 5) + 1
    while True:
        magnitude = rng.randrange(sigma)
        if not bernoulli_exp(rng, magnitude, sigma):
            continue
        while bernoulli_exp(rng, 1, 1):
            magnitude += sigma
        negative = rng.randrange(2)
        if negative and magnitude == 0:
            continue
        if bernoulli_exp(rng, (magnitude - sigma) ** 2, 2 * sigma ** 2):
            magnitude = min(magnitude, clients * sensitivity)
            return -magnitude if negative else magnitude


def generate(workload, n, d, owner, rng, bit_width=8):
    def quantize(value, lower, upper):
        rounded = math.copysign(math.floor(abs(value) + 0.5), value)
        return int(min(upper, max(lower, rounded)))

    if workload == "selection":
        rows = [[0] * d for _ in range(n)]
        for row in rows:
            row[rng.randrange(d)] = 1
        noise = []
        for _ in range(d):
            u = rng.uniform(1e-12, 1.0)
            code = quantize(128 - 2 * math.log(-math.log(u)), 0, 255) if u < 1.0 else 255
            noise.append(code)
    else:
        width = d + d * d if workload == "lcb" else 1
        rows = [[rng.randrange(1 << bit_width) for _ in range(width)] for _ in range(n)]
        if workload == "gausssum":
            noise = [gaussian_noise(rng, n, bit_width)]
        else:
            count = n * width if workload == "lcb" else 1
            rate = 1 / math.log(n) if workload == "lcb" else 1.0
            half = 1 << (bit_width - 1)
            noise = [quantize(rng.choice((-1, 1)) * rng.expovariate(rate), -half, half - 1)
                     for _ in range(count)]
    expected = expected_release(workload, rows, noise, bit_width)
    return Fixture(workload, d, owner, rows, noise, expected, bit_width)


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
                        else:
                            generate(workload, n, d, args.noise_owner, rng, bit_width).write(path)
                        print(path)
    except (OSError, ValueError) as error:
        parser.exit(1, f"{error}\n")


if __name__ == "__main__":
    main()
