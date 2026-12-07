"""Run known-answer Gaussian-sum preflights with separate loopback processes."""
import argparse
import csv
import os
from pathlib import Path
import re
import subprocess
import time


BIN = Path(__file__).resolve().parents[1] / "bin" / "integration"
K = 2
NB = 2
SHARES = 2


def input_fixture(n, partition):
    values = [(i + 1) % (1 << K) for i in range(n)]
    noise = 1 if n == 4 else -1
    limit = n * ((1 << K) - 1)
    noise_bits = max(NB, limit.bit_length() + 1)

    def lsb(value, width):
        return "".join(str((value >> bit) & 1) for bit in range(width))

    bits = "".join(lsb(v, K) for v in values) + lsb(noise, noise_bits) + "1"
    if partition == "unbal":
        assignments = [bits] + [""] * (n - 1)
    else:
        base, extra = divmod(len(bits), n)
        ends = [i * base + min(i, extra) for i in range(n + 1)]
        assignments = [bits[a:b] for a, b in zip(ends, ends[1:])]
    expected = min(limit, max(0, sum(values) + noise))
    return assignments, expected, noise, len(bits), limit.bit_length()


def metrics(log, prefix):
    lines = [line for line in log.splitlines() if line.startswith(prefix + " ")]
    if len(lines) != 1:
        raise ValueError(f"Expected one {prefix} line, found {len(lines)}")
    return dict(field.split("=", 1) for field in lines[0].split()[1:])


def run_case(n, partition, port, case_dir, table_dir, omp):
    assignments, expected, noise, wires, output_width = input_fixture(n, partition)
    case_dir.mkdir()
    lookup = case_dir / "bin"
    lookup.mkdir()
    for name in ("lookup_12.mmap.bin", "lookup_20.mmap.bin"):
        (lookup / name).symlink_to(table_dir / name)
    common = ["--clients", str(n), "--port", str(port), "--partition", partition,
              "--circuit", "gausssum", "--K", str(K), "--NB", str(NB), "--shares", str(SHARES)]
    roles = [("relay", [BIN / "relay", str(n), str(port)]),
             ("analyzer", [BIN / "evaluator", *common])]
    for i, bits in enumerate(assignments):
        roles.append((f"client-{i}", [BIN / "client", "--host", "127.0.0.1", "--port",
                                      str(port), "--id", str(i), "--input", bits]))
    env = dict(os.environ, OMP_NUM_THREADS=str(omp))
    children = {}
    start = time.monotonic()
    try:
        for role, command in roles:
            with (case_dir / f"{role}.log").open("x") as log:
                children[role] = subprocess.Popen(command, cwd=case_dir, env=env,
                                                  stdout=log, stderr=subprocess.STDOUT)
        while any(p.poll() is None for p in children.values()):
            for role, child in children.items():
                if child.returncode:
                    raise RuntimeError(f"{role} failed; see {case_dir}/{role}.log")
            if time.monotonic() - start > 240:
                raise TimeoutError(f"Protocol timed out; see {case_dir}")
            time.sleep(0.05)
        for role, child in children.items():
            if child.returncode:
                raise RuntimeError(f"{role} failed; see {case_dir}/{role}.log")
    finally:
        for child in children.values():
            if child.poll() is None:
                child.kill()
        for child in children.values():
            child.wait()
    elapsed = time.monotonic() - start
    alog = (case_dir / "analyzer.log").read_text()
    output, = re.findall(r"^\[Evaluator\] Output bits: ([01]+)$", alog, re.MULTILINE)
    decoded = int(output[::-1], 2)
    if decoded != expected or len(output) != output_width:
        raise ValueError(f"{partition} N={n}: expected {expected}, got bits {output}")
    a = metrics(alog, "P3_ANALYZER")
    r = metrics((case_dir / "relay.log").read_text(), "P3_RELAY")
    clients = [metrics((case_dir / f"client-{i}.log").read_text(), "P3_CLIENT") for i in range(n)]
    nr = sum(int(c["records"]) for c in clients)
    payload = sum(int(c["payload_bytes"]) for c in clients)
    inputs = wires * 16 * SHARES
    boundaries = nr - inputs
    ingress = sum(int(c["relay_wire_bytes"]) for c in clients)
    egress = int(r["egress_wire_bytes"])
    if (inputs != int(a["input_records"]) or boundaries != int(a["boundary_records"]) or
            ingress != int(r["ingress_wire_bytes"]) or ingress != payload + 4 * (nr + n) or
            egress != payload + 4 * (nr + 1) or
            int(r["records"]) != nr or int(a["records"]) != nr or
            int(r["payload_bytes"]) != payload or int(a["payload_bytes"]) != payload or
            boundaries < 0 or boundaries % (32 * SHARES) or
            (partition == "topo_bal" and boundaries == 0) or
            payload != inputs * 1980 + boundaries * 1020):
        raise ValueError(f"Share counts or byte totals disagree; see {case_dir}")
    return dict(clients=n, partition=partition, k=K, requested_noise_bits=NB,
                effective_noise_bits=wires-n*K-1, fixed_noise=noise, shares=SHARES,
                omp_threads_per_client=omp, expected=expected, decoded=decoded,
                decoded_lsb_first=output, input_records=inputs, boundary_records=boundaries,
                client_are_sum_s=sum(float(c["are_s"]) for c in clients),
                client_encrypt_sum_s=sum(float(c["encrypt_s"]) for c in clients),
                relay_ingress_s=r["ingress_s"], relay_permute_s=r["permute_s"],
                analyzer_decrypt_s=a["decrypt_s"], analyzer_aggregate_s=a["aggregate_s"],
                are_decode_s=a["decode_s"], launcher_wall_s=round(elapsed, 6),
                client_relay_payload_bytes=payload, relay_analyzer_payload_bytes=int(a["payload_bytes"]),
                client_relay_framed_bytes=ingress, relay_analyzer_framed_bytes=egress,
                evaluator_client_direct_bytes=int(a["direct_bytes"]),
                client_evaluator_direct_bytes=sum(int(c["direct_bytes"]) for c in clients))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--out", required=True, type=Path, help="fresh run directory")
    parser.add_argument("--table-dir", required=True, type=Path, help="existing lookup mmap files")
    parser.add_argument("--clients", type=int, nargs="+", choices=[2, 4, 8], default=[2, 4, 8])
    parser.add_argument("--partitions", nargs="+", choices=["topo_bal", "unbal"], default=["topo_bal", "unbal"])
    parser.add_argument("--base-port", type=int, default=26500)
    parser.add_argument("--omp", type=int, default=2, choices=[1, 2])
    args = parser.parse_args()
    table_dir = args.table_dir.resolve()
    for name in ("lookup_12.mmap.bin", "lookup_20.mmap.bin"):
        if not (table_dir / name).is_file():
            parser.error(f"Missing {table_dir/name}")
    for role in ("relay", "client", "evaluator"):
        if not os.access(BIN / role, os.X_OK):
            parser.error(f"Build {BIN/role} first")
    out = args.out.resolve()
    out.mkdir(parents=True, exist_ok=False)
    port = args.base_port
    with (out / "gaussian.csv").open("x", newline="") as f:
        writer = None
        for partition in args.partitions:
            for n in args.clients:
                row = run_case(n, partition, port, out / f"{partition}-{n}", table_dir, args.omp)
                if writer is None:
                    writer = csv.DictWriter(f, fieldnames=row, lineterminator="\n")
                    writer.writeheader()
                writer.writerow(row)
                f.flush()
                print(f"{partition} N={n}: decoded {row['decoded']} (expected {row['expected']}), "
                      f"{row['input_records']} input and {row['boundary_records']} boundary shares", flush=True)
                port += 32


if __name__ == "__main__":
    main()
