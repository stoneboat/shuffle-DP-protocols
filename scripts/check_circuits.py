"""Check ARE public setup and workload semantics, without reading benchmark results.

From the repo root, build src/are-protocol-network/bin/setup, then run
python3 -B scripts/check_circuits.py
Use --sizes 8 32 for a fast subset. This test uses synthetic data only.
"""
import argparse
from array import array
from pathlib import Path
from random import Random
import subprocess
import tempfile

from fixtures.comparison import generate


def require(condition, message):
    if not condition:
        raise RuntimeError(message)


def read_plan(path):
    data = array("i")
    data.frombytes(path.read_bytes())
    require(data.itemsize == 4, "Expected native 32-bit ints")
    pos = 9

    def vector(pairs=False):
        nonlocal pos
        count = data[pos]
        pos += 1
        end = pos + count * (2 if pairs else 1)
        part = data[pos:end]
        pos = end
        if pairs:
            return list(zip(part[::2], part[1::2]))
        return part

    plan = (data[:9], vector(True), vector(True), vector(), vector(),
            vector(), vector(), vector(True))
    require(pos == len(data), f"Bad length in {path}")
    return plan


def reference(f):
    # Compute the answers independently of the fixture reader and C++ decoder.
    if f.workload == "gausssum":
        return max(0, min(255 * len(f.rows), sum(r[0] for r in f.rows) + f.noise[0]))
    if f.workload == "selection":
        counts = list(f.noise)
        for row in f.rows:
            counts[row.index(1)] += 1
        return counts.index(max(counts))
    if f.workload == "distinct":
        return len(set(r[0] for r in f.rows)) + f.noise[0]
    result = []
    width = len(f.rows[0])
    mask = (1 << f.lcb_bits) - 1
    # Each noisy node is its interval sum plus one fresh coordinate vector.
    for t in range(1, len(f.rows) + 1):
        row = [0] * width
        while t:
            start = t & (t - 1)
            for j in range(width):
                row[j] += f.noise[(t - 1) * width + j] + sum(r[j] for r in f.rows[start:t])
            t = start
        result.extend(x & mask for x in row)
    return result


def check(public, f, owners, input_bits):
    n = len(f.rows)
    expected_outgoing = [[] for _ in range(n)]
    expected_choices = [[] for _ in range(n)]
    by_owner = [[] for _ in range(n)]
    for w, owner in enumerate(owners):
        by_owner[owner].append(w)
    sent, selections, decoders, and_loads, inputs, pairs, pins = [], [], [], [], [], [], []
    cursor = 0
    for c in range(n):
        header, incoming, outgoing, outputs, gates, owned, garbled, choices = read_plan(public / f"client-{c}.bin")
        clients, cid, ni, nw, ng, out_n, base, lo, hi = header
        if c == 0:
            common = tuple(header[2:7])
            producer = [-1] * nw
            values = bytearray(nw)
            values[:ni] = input_bits
        require((clients, cid, ni) == (n, c, len(owners)) and common == tuple(header[2:7]), "Metadata mismatch")
        require(lo == cursor and lo <= hi and len(gates) == 4 * (hi - lo), "Cut overlap or gap")
        cursor = hi
        required_inputs, required_edges = set(), set()
        count = num_and = 0
        # EMP 0.3.0 gate codes. Reconstruct the graph from actual pins, without
        # relying on setup's wire_partition, input routing or transfer lists.
        for a, b, w, op in zip(*[iter(gates)] * 4):
            require(ni <= w < nw and producer[w] < 0, "Repeated gate output")
            for pin in ((a,) if op == 2 else (a, b)):
                if 0 <= pin < ni:
                    required_inputs.add(pin)
                else:
                    require(ni <= pin < nw and producer[pin] >= 0, "Missing upstream wire")
                    if producer[pin] != c:
                        required_edges.add((pin, producer[pin]))
                        count += 1
            producer[w] = c
            if op == 0:
                values[w] = values[a] & values[b]
                num_and += 1
            elif op == 1:
                values[w] = values[a] ^ values[b]
            elif op == 2:
                values[w] = 1 - values[a]
            else:
                raise ValueError(f"Unknown opcode {op}")
        require(sorted(required_edges) == sorted(incoming), "Wrong incoming PX-ARE transfers")
        require(sorted(required_inputs) == list(garbled), "Wrong primary OT transfers")
        require(list(owned) == by_owner[c], "Ownership order differs from client input file")
        for wire, previous in required_edges:
            expected_outgoing[previous].append((wire, c))
        for wire in required_inputs:
            expected_choices[owners[wire]].append((wire, c))
        for w in outputs:
            require(producer[w] == c, "Wrong output decoder owner")
        sent.append(outgoing)
        selections.append(choices)
        decoders.extend(outputs)
        and_loads.append(num_and)
        inputs.append(len(required_inputs))
        pairs.append(len(required_edges))
        pins.append(count)
    require(cursor == ng and base + out_n == nw, "Incomplete circuit")
    require(sorted(decoders) == list(range(base, nw)), "Decoding set differs from final outputs")
    for c in range(n):
        require(sorted(expected_outgoing[c]) == sorted(sent[c]), "Wrong outgoing PX-ARE transfers")
        require(sorted(expected_choices[c]) == sorted(selections[c]), "Wrong OT receiver list")
    bits = "".join(map(str, values[base:]))
    if f.workload == "lcb":
        # Check the raw noisy Fenwick nodes before any postprocessing.
        node = []
        width = len(f.rows[0])
        for i in range(0, len(bits), f.lcb_bits):
            node.append(int(bits[i:i + f.lcb_bits][::-1], 2))
        require(len(node) == n * width, "Wrong number of Fenwick nodes")
        prefix = [0] * width
        for i, value in enumerate(node):
            t = i // width + 1
            parent = t & (t - 1)
            prefix.append((value + prefix[parent * width + i % width]) % (1 << f.lcb_bits))
        observed = prefix[width:]
    else:
        observed = int(bits[::-1], 2)
        if f.workload == "distinct":
            observed += 1 - (int(bits[-1]) << len(bits))
    require(observed == reference(f), f"Release differs for {f.workload} N={n}")
    return (ng, sum(inputs), sum(pairs), sum(pins), max(pairs), max(pins),
            max(and_loads), sum(and_loads), int(5 * n * max(and_loads) > 6 * sum(and_loads)))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--sizes", nargs="+", type=int, default=[2**k for k in range(3, 11)])
    parser.add_argument("--setup", type=Path, default=Path("src/are-protocol-network/bin/setup"))
    args = parser.parse_args()
    print("workload,n,mode,gates,input_ot,px_transfers,cross_pins,max_in_transfers,max_in_pins,max_and,total_and,above_120pct")
    for work, dim in [("gausssum", 0), ("selection", 8), ("lcb", 2), ("distinct", 0)]:
        for n in args.sizes:
            f = generate(work, n, dim, 0, Random(f"test-{work}-{n}"))
            with tempfile.TemporaryDirectory() as directory:
                root = Path(directory)
                ownership = f.write_are_inputs(root)
                owners = list(map(int, ownership.read_text().split()))
                data = [iter((root / f"client-{i}.txt").read_text().strip()) for i in range(n)]
                inputs = bytearray(int(next(data[owner])) for owner in owners)
                require(all(next(it, None) is None for it in data), "Unrouted input bits")
                for mode in ("unbal", "min_max_in"):
                    setup = root / mode
                    subprocess.run([args.setup, "--clients", str(n), "--out", setup, "--partition", mode,
                                    "--circuit", "select" if work == "selection" else work,
                                    "--D", str(dim or 2), "--input-owners", ownership],
                                   stdout=subprocess.DEVNULL, check=True)
                    counts = check(setup / "public", f, owners, inputs)
                    print(work, n, mode, *counts, sep=",", flush=True)


if __name__ == "__main__":
    main()
