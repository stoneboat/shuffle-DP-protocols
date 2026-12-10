"""Read, generate, and replay shared comparison fixtures."""

from dataclasses import dataclass
import os
import tempfile
from typing import Optional, Union

from .noise import (biased_gumbel, discrete_gaussian, discrete_laplace, lcb_scale,
                    lcb_word_bits, rounded_laplace, signed_word)


FORMAT = "are-comparison-v1"
LCB_FORMAT = "lcb-discrete-v3"
PREVIOUS_LCB_FORMAT = "lcb-discrete-v2"
WORKLOADS = ("selection", "distinct", "gausssum", "lcb")


def fixture_path(root, workload, clients, dimension, repetition, *, lcb_format=LCB_FORMAT):
    size = f"n{clients}-d{dimension}" if workload in ("selection", "lcb") else f"n{clients}"
    suffixes = {FORMAT: "", PREVIOUS_LCB_FORMAT: "-discrete", LCB_FORMAT: "-discrete-v3"}
    mechanism = suffixes[lcb_format] if workload == "lcb" else ""
    return root / f"{workload}-{size}{mechanism}-r{repetition:02d}.txt"


def gaussian_sum(values, noise, bit_width):
    limit = len(values) * ((1 << bit_width) - 1)
    return min(limit, max(0, sum(values) + noise))


def noisy_prefixes(data, node_noise, word_bits=64):
    """Return signed prefixes in round order, with each Fenwick cover added once."""
    dimensions = len(data[0])
    totals = [0] * dimensions
    result = []
    for t, row in enumerate(data, 1):
        totals = [a + b for a, b in zip(totals, row)]
        covered = totals.copy()
        node = t
        while node:
            covered = [a + b for a, b in zip(covered, node_noise[node - 1])]
            node -= node & -node
        result.extend(signed_word(value, word_bits) for value in covered)
    return result


def expected_release(workload, rows, noise, bit_width=8, lcb_bits=None):
    if workload == "selection":
        scores = [sum(votes) + offset for votes, offset in zip(zip(*rows), noise)]
        return max(range(len(scores)), key=scores.__getitem__)
    if workload == "distinct":
        return len({row[0] for row in rows}) + noise[0]
    if workload == "gausssum":
        return gaussian_sum([row[0] for row in rows], noise[0], bit_width)
    width = len(rows[0])
    return noisy_prefixes(rows, [noise[i:i + width] for i in range(0, len(noise), width)],
                          lcb_bits or lcb_word_bits(len(rows), width, bit_width))


@dataclass
class Fixture:
    workload: str
    dimension: int
    noise_owner: int
    rows: list
    noise: list
    expected: Union[int, list]
    bit_width: int = 8
    legacy_lcb: bool = False
    lcb_bits: Optional[int] = None

    def __post_init__(self):
        if self.workload == "lcb" and self.lcb_bits is None:
            self.lcb_bits = lcb_word_bits(len(self.rows), len(self.rows[0]), self.bit_width)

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
            lcb_bits = None
            if workload == "lcb":
                if version not in (FORMAT, PREVIOUS_LCB_FORMAT, LCB_FORMAT):
                    raise ValueError("unsupported LCB fixture version")
                if version == LCB_FORMAT:
                    bits, *release = release
                    lcb_bits = int(bits)
                expected = list(map(int, release))
            else:
                if version != FORMAT or workload not in WORKLOADS:
                    raise ValueError("unsupported fixture version or workload")
                scalar, = release
                expected = int(scalar)
            rows = [list(map(int, line.split())) for line in data]
            noise = list(map(int, noise_line.split()))
            legacy_lcb = workload == "lcb" and version == FORMAT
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
                if workload == "lcb" and not legacy_lcb:
                    minimum = lcb_word_bits(clients, width, bit_width)
                    if version == PREVIOUS_LCB_FORMAT:
                        # V2 omitted the word width and used this older sizing rule.
                        scale = lcb_scale(clients, width, bit_width)
                        tail = 2 * scale * (41 + (clients * width).bit_length() + clients.bit_length())
                        lcb_bits = 1 + (clients * max_value + tail).bit_length()
                    if not minimum <= lcb_bits <= 64:
                        raise ValueError("invalid LCB release width")
                    half = 1 << (lcb_bits - 1)
                    low, high = -half, half - 1
                if workload == "gausssum":
                    high = clients * max_value
                    low = -high
                if len(noise) != count or any(x < low or x > high for x in noise):
                    raise ValueError("invalid signed noise count or value")
            if expected_release(workload, rows, noise, bit_width, lcb_bits) != expected:
                raise ValueError("expected release disagrees with the plaintext reference")
        except (OSError, ValueError) as error:
            raise ValueError(f"{path}: {error}") from error
        return cls(workload, dimension, owner, rows, noise, expected, bit_width, legacy_lcb, lcb_bits)

    def write(self, path):
        release = self.expected if isinstance(self.expected, list) else [self.expected]
        width = [self.bit_width] if self.workload in ("gausssum", "lcb") else []
        version = FORMAT
        if self.workload == "lcb" and not self.legacy_lcb:
            version = LCB_FORMAT
            width.append(self.lcb_bits)
        with tempfile.NamedTemporaryFile(mode="w", dir=path.parent, encoding="ascii") as file:
            print(version, file=file)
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
        noise_width = self.lcb_bits if self.workload == "lcb" else 8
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
                row_bits = len(row) * noise_width
                start = client * row_bits
                local_noise = noise_bits[start:start + row_bits]
            else:
                local_noise = noise_bits if client == self.noise_owner else ""
            (directory / f"client-{client}.txt").write_text(data + local_noise + "\n", encoding="ascii")
        if self.workload == "lcb":
            for client, row in enumerate(self.rows):
                owners.extend([str(client)] * (len(row) * noise_width))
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


def generate(workload, n, d, owner, rng, bit_width=8):
    if workload == "selection":
        rows = [[0] * d for _ in range(n)]
        for row in rows:
            row[rng.randrange(d)] = 1
        noise = [biased_gumbel(rng) for _ in range(d)]
    else:
        width = d + d * d if workload == "lcb" else 1
        rows = [[rng.randrange(1 << bit_width) for _ in range(width)] for _ in range(n)]
        if workload == "gausssum":
            noise = [discrete_gaussian(rng, n, bit_width)]
        elif workload == "lcb":
            scale = lcb_scale(n, width, bit_width)
            word_bits = lcb_word_bits(n, width, bit_width)
            noise = [signed_word(discrete_laplace(rng, scale), word_bits) for _ in range(n * width)]
        else:
            noise = [rounded_laplace(rng, bit_width)]
    expected = expected_release(workload, rows, noise, bit_width)
    return Fixture(workload, d, owner, rows, noise, expected, bit_width)
