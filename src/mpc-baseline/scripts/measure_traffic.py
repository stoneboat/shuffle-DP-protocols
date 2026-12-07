"""Run separate, untimed Semi2k trials and count inter-party TLS stream bytes."""
import argparse
import csv
import os
from pathlib import Path
import tempfile

from benchmark import (compile_program, execute_servers, fixture, prepare_servers,
                       provision, stage_inputs)
from peer_meter import PeerMeter


def measure(framework, binary, workspace, certs, workload, clients, candidates, batch):
    name = compile_program(framework, workspace, workload, clients, candidates)
    rows, expected = fixture(workload, clients, candidates)
    with tempfile.TemporaryDirectory(dir=workspace) as directory:
        run = Path(directory)
        hosts = prepare_servers(run, workspace, certs)
        ports = [int(line.rsplit(":", 1)[1]) for line in hosts.read_text().splitlines()]
        stage_inputs(rows, run / "ingress")
        with PeerMeter(run, ports) as meter:
            actual, stats, _, _ = execute_servers(binary, name, run, meter.hostfiles, batch)
    if actual != expected:
        raise RuntimeError(f"{name}: expected {expected}, got {actual}")
    if min(meter.sent_bytes) <= 0:
        raise RuntimeError(f"{name}: incomplete meter observations {meter.sent_bytes}")
    if stats[0]["reported_global_mb"] != stats[1]["reported_global_mb"]:
        raise RuntimeError(f"{name}: inconsistent VM communication counters")
    return dict(workload=workload, clients=clients, candidates=candidates or "",
                expected=expected, output=actual, batch_size=batch,
                tcp_bytes_p0_to_p1=meter.sent_bytes[0], tcp_bytes_p1_to_p0=meter.sent_bytes[1],
                tcp_total_bytes=sum(meter.sent_bytes), vm_reported_global_mb=stats[0]["reported_global_mb"])


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--mp-spdz", type=Path, required=True)
    parser.add_argument("--binary", type=Path, help="default: MP-SPDZ/semi2k-party.x")
    parser.add_argument("--output", type=Path, required=True, help="fresh output CSV file")
    parser.add_argument("--clients", type=int, nargs="+", default=[4, 8, 16, 32])
    parser.add_argument("--candidates", type=int, nargs="+", default=[4, 8])
    parser.add_argument("--batch-size", type=int, default=1000)
    args = parser.parse_args()
    if len(os.sched_getaffinity(0)) > 12:
        parser.error("limit the run to at most 12 assigned cores with taskset")
    if min(args.clients) < 1 or min(args.candidates) < 2 or args.batch_size < 1:
        parser.error("expected N >= 1, D >= 2 and a positive batch size")
    mp = args.mp_spdz.resolve()
    binary = (args.binary or mp / "semi2k-party.x").resolve()
    if not binary.is_file():
        parser.error(f"VM missing: {binary}")
    args.output.parent.mkdir(parents=True, exist_ok=True)
    os.umask(0o077)
    with tempfile.TemporaryDirectory(prefix="semi2k-traffic-") as tmp, args.output.open("x", newline="") as stream:
        workspace = Path(tmp)
        certs = provision(workspace)
        writer = None
        for n in args.clients:
            for w, d in [("selection", d) for d in args.candidates] + [("distinct", 0)]:
                row = measure(mp, binary, workspace, certs, w, n, d, args.batch_size)
                if writer is None:
                    writer = csv.DictWriter(stream, fieldnames=list(row), lineterminator="\n")
                    writer.writeheader()
                writer.writerow(row)
                stream.flush()
                print(f"{w} N={n} D={d or '-'}: {row['tcp_total_bytes']} TCP stream bytes", flush=True)


if __name__ == "__main__":
    main()
