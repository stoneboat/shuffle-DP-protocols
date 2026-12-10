"""Independent plaintext oracles and public inputs for MPC preflight experiments."""

from pathlib import Path
import sys

sys.path.insert(0, str(Path(__file__).resolve().parents[3] / "scripts"))
from discrete_noise import lcb_word_bits


SELECTION_OFFSETS = (128, 130, 130, 127)
DISTINCT_OFFSET = -2


def selected(rows):
    """Return the lowest index achieving the largest noisy column sum."""
    if not rows or len(rows[0]) < 2:
        raise ValueError("selection requires at least one row and two candidates")
    d = len(rows[0])
    if any(len(row) != d or any(x not in (0, 1) for x in row) for row in rows):
        raise ValueError("expected a fixed-width binary vector per client")
    scores = [sum(column) + SELECTION_OFFSETS[j % len(SELECTION_OFFSETS)]
              for j, column in enumerate(zip(*rows))]
    return max(range(d), key=scores.__getitem__)


def distinct(rows):
    """Return the number of unique bytes plus the fixed signed offset."""
    if not rows or any(len(row) != 1 or not 0 <= row[0] <= 255 for row in rows):
        raise ValueError("expected one unsigned byte per client")
    return len({row[0] for row in rows}) + DISTINCT_OFFSET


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
        half = 1 << (word_bits - 1)
        result.extend((value + half) % (2 * half) - half for value in covered)
    return result


def fixture(workload, n, d=0, case="benchmark", *, bit_width=8, noise_owner=0):
    """Return the list of client input rows and the expected release."""
    if n < 1:
        raise ValueError("expected at least one client")
    if workload == "selection":
        if d < 2:
            raise ValueError("selection requires at least two candidates")
        if case == "binary":
            # Covers the appendix's full binary-vector domain, including an empty vote.
            active = ((0, 2, 3), (0, 3), (), (0, 3))
            rows = [[int(j in active[i % len(active)]) for j in range(d)] for i in range(n)]
            return rows, selected(rows)
        if case == "benchmark":
            choices = [(3 * i + i // 3) % d for i in range(n)]
        elif case == "tie" and d >= 3 and n % 2 == 0:
            choices = [1 + (i % 2) for i in range(n)]
        elif case == "last":
            choices = [d - 1] * n
        else:
            raise ValueError(f"invalid selection fixture: {case}, n={n}, d={d}")
        rows = [[int(j == choice) for j in range(d)] for choice in choices]
        return rows, selected(rows)
    if workload == "distinct":
        if case == "benchmark":
            pattern = [255, 0, 255, 128, 127, 0, 1, 128]
            rows = [[pattern[i % len(pattern)]] for i in range(n)]
        elif case == "equal":
            rows = [[255] for i in range(n)]
        elif case == "unique" and n <= 256:
            rows = [[(255 - i) % 256] for i in range(n)]
        else:
            raise ValueError(f"invalid distinct fixture: {case}, n={n}")
        return rows, distinct(rows)
    if workload == "gausssum":
        max_value = (1 << bit_width) - 1
        if case == "benchmark":
            values = [(17 + 73 * i) & max_value for i in range(n)]
            noise = -max(1, max_value // 4)
        elif case == "lower-clamp":
            values, noise = [0] * n, -1
        elif case == "upper-clamp":
            values, noise = [max_value] * n, 1
        else:
            raise ValueError(f"invalid Gaussian fixture: {case}")
        rows = [[value] for value in values]
        rows[noise_owner].append(noise)
        return rows, gaussian_sum(values, noise, bit_width)
    if workload == "lcb":
        dimensions = d + d * d
        max_value = (1 << bit_width) - 1
        if case in ("benchmark", "private"):
            data = [[(17 * t + 3 * j + 1) & max_value for j in range(dimensions)]
                    for t in range(n)]
            if case == "private":
                return data, None
            pattern = (-140, 300, 0, 3, -1)
            node_noise = [[pattern[(t+j) % len(pattern)]
                           for j in range(dimensions)] for t in range(n)]
        elif case == "negative":
            data = [[0] * dimensions for _ in range(n)]
            node_noise = [[-1] * dimensions for _ in range(n)]
        else:
            raise ValueError(f"invalid LCB fixture: {case}")
        rows = [row + noise for row, noise in zip(data, node_noise)]
        return rows, noisy_prefixes(data, node_noise, lcb_word_bits(n, dimensions, bit_width))
    raise ValueError(f"unknown workload: {workload}")


if __name__ == "__main__":
    # Hand-computed cases also check the fixture/oracle convention.
    assert fixture("selection", 4, 4, "benchmark")[1] == 2
    assert fixture("selection", 4, 4, "tie")[1] == 1
    assert fixture("selection", 4, 4, "last")[1] == 3
    assert fixture("selection", 4, 4, "binary")[1] == 0  # noisy scores 131, 130, 131, 130
    assert fixture("distinct", 4)[1] == 1
    assert fixture("distinct", 4, case="equal")[1] == -1
    assert fixture("distinct", 4, case="unique")[1] == 2
    assert fixture("gausssum", 2, case="lower-clamp")[1] == 0
    assert fixture("gausssum", 2, case="upper-clamp", bit_width=2)[1] == 6
    gaussian_rows, gaussian_answer = fixture("gausssum", 4, bit_width=2, noise_owner=1)
    assert gaussian_rows == [[1], [2, -1], [3], [0]] and gaussian_answer == 5
    lcb_rows, lcb_answer = fixture("lcb", 3, 1, "negative", bit_width=1, noise_owner=1)
    assert lcb_rows == [[0, 0, -1, -1]] * 3
    assert lcb_answer == [-1, -1, -1, -1, -2, -2]
    print("Plaintext fixture checks passed")
