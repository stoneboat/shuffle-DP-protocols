"""Independent plaintext oracles and public inputs for MPC preflight experiments."""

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


def fixture(workload, n, d=0, case="benchmark"):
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
    print("Seven plaintext fixture checks passed")
