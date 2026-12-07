"""Benchmark two Semi2k servers and external one-message-per-server clients on Linux."""
import argparse
from contextlib import ExitStack
import csv
import os
from pathlib import Path
import re
import signal
import socket
import statistics
import subprocess
import sys
import tempfile
import time

PACKAGE = Path(__file__).resolve().parents[1]
sys.path[:0] = [str(PACKAGE / "client"), str(PACKAGE / "programs")]
from ingress import stage_inputs, stage_ready_inputs
from reference import fixture

NUMBER = r"[+\-]?(?:\d*\.)?\d+(?:[Ee][+\-]?\d+)?"
PHASE = (rf"({NUMBER}) seconds"
         rf"(?: \(({NUMBER}) MB, (\d+) rounds, [^)]*\))?")


def capture(pattern, log):
    match = re.search(pattern, log, re.MULTILINE)
    if not match:
        raise ValueError(f"Missing VM statistic matching {pattern!r}\n{log}")
    return match


def parse_server(log):
    phases = capture(r"^Spent " + PHASE + " on the online phase and " + PHASE
                     + r" on the preprocessing/offline phase\.", log).groups()
    result = {}
    for name, (seconds, mb, rounds) in zip(("online", "prep"), (phases[:3], phases[3:])):
        result[name + "_s"] = float(seconds)
        result[name + "_sent_mb"] = float(mb or 0)
        result[name + "_rounds"] = int(rounds or 0)
    for name, timer in (("vm", ""), ("reveal", "1"), ("inputs_compute", "2")):
        result[name + "_s"] = float(capture(f"^Time{timer} = ({NUMBER}) seconds", log)[1])
    result["reported_sent_mb"] = float(capture(r"^Data sent = (" + NUMBER + ") MB", log)[1])
    result["reported_rounds"] = int(capture(r"^Data sent = .*? MB in ~(\d+) rounds", log)[1])
    result["reported_global_mb"] = float(capture(r"^Global data sent = (" + NUMBER + ") MB", log)[1])
    one_off = re.search(r"^One-off global communication: (" + NUMBER + ") MB", log, re.M)
    result["one_off_global_mb"] = float(one_off[1]) if one_off else None
    result["vm_setup_s"] = float(capture(r"^Setup took (" + NUMBER + ") seconds", log)[1])
    return result


def compile_program(framework, workspace, workload, n, d):
    args = [workload, str(n)] + ([str(d)] if workload == "selection" else [])
    name = "-".join(args)
    schedule = workspace / "Programs" / "Schedules" / (name + ".sch")
    if not schedule.exists():
        subprocess.run([sys.executable, str(framework / "compile.py"), "-R", "64",
                        str(PACKAGE / "programs" / (workload + ".mpc")), *args[1:]],
                       cwd=workspace, check=True)
    return name


def provision(workspace):
    certs = workspace / "certs"
    certs.mkdir()
    for party in range(2):
        subprocess.run(["openssl", "req", "-x509", "-newkey", "rsa:2048", "-nodes", "-days", "1",
                        "-subj", f"/CN=P{party}", "-out", str(certs / f"P{party}.pem"),
                        "-keyout", str(certs / f"P{party}.key")], check=True,
                       stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    subprocess.run(["openssl", "rehash", str(certs)], check=True)
    return certs


def prepare_servers(run, workspace, certs):
    # Give each process both public certificates and only its own secret key.
    for party in range(2):
        home = run / f"vm{party}"
        data = home / "Player-Data"
        data.mkdir(parents=True)
        (home / "Programs").symlink_to(workspace / "Programs", target_is_directory=True)
        for item in certs.iterdir():
            if item.is_symlink() or item.suffix == ".pem" or item.name == f"P{party}.key":
                (data / item.name).symlink_to(item)
    # The OS chooses unused local ports. Hold both reservations until the list is ready.
    hosts = run / "hosts"
    with ExitStack() as stack:
        reservations = [stack.enter_context(socket.socket()) for _ in range(2)]
        for sock in reservations:
            sock.bind(("127.0.0.1", 0))
        hosts.write_text("".join(f"127.0.0.1:{sock.getsockname()[1]}\n" for sock in reservations))
    return hosts


def execute_servers(binary, name, run, hosts, batch_size):
    hosts_per_party = (hosts, hosts) if isinstance(hosts, Path) else hosts
    processes = []
    start = time.perf_counter()
    with ExitStack() as stack:
        try:
            for party in range(2):
                log = stack.enter_context((run / f"vm{party}.log").open("w"))
                measure = ["/usr/bin/time", "-f", "%M", "-o", str(run / f"rss{party}")]
                cmd = [str(binary), "-N", "2", "-p", str(party), "-ip", str(hosts_per_party[party]),
                       "-IF", str(run / "ingress" / f"party-{party}" / "Input"),
                       "-b", str(batch_size), "-e", "-v", name]
                processes.append(subprocess.Popen(measure + cmd, cwd=run / f"vm{party}",
                                                  stdout=log, stderr=subprocess.STDOUT,
                                                  start_new_session=True))
            deadline = time.monotonic() + 180
            while any(proc.poll() is None for proc in processes):
                if any(proc.returncode not in (None, 0) for proc in processes):
                    break
                if time.monotonic() >= deadline:
                    raise TimeoutError("Semi2k exceeded the 180 s per-run limit")
                time.sleep(.001)
        finally:
            for proc in processes:
                if proc.poll() is None:
                    try:
                        os.killpg(proc.pid, signal.SIGKILL)
                    except ProcessLookupError:
                        pass
                proc.wait()
    finished = time.perf_counter()
    logs = [(run / f"vm{p}.log").read_text() for p in range(2)]
    if any(proc.returncode != 0 for proc in processes):
        raise RuntimeError("\n".join(logs))
    outputs = re.findall(r"^RESULT (-?\d+)$", "\n".join(logs), re.M)
    if len(outputs) != 1:
        raise RuntimeError(f"Expected a single printed release, found {outputs!r}")
    stats = [parse_server(log) for log in logs]
    for party, record in enumerate(stats):
        record["peak_rss_kib"] = int((run / f"rss{party}").read_text())
    return int(outputs[0]), stats, finished - start, finished


def run_trial(framework, binary, workspace, certs, workload, n, d, case, rep, batch,
              ready_clients=False):
    name = compile_program(framework, workspace, workload, n, d)
    rows, expected = fixture(workload, n, d, case)
    with tempfile.TemporaryDirectory(dir=workspace, prefix="trial-") as folder:
        run = Path(folder)
        hosts = prepare_servers(run, workspace, certs)
        start = time.perf_counter()
        release_time = None
        if ready_clients:
            clients, release_time = stage_ready_inputs(rows, run / "ingress")
        else:
            clients = stage_inputs(rows, run / "ingress")
        ingress_s = time.perf_counter() - start
        actual, servers, server_s, finished = execute_servers(binary, name, run, hosts, batch)
    if actual != expected:
        raise RuntimeError(f"{name}/{case}: expected {expected}, got {actual}")
    identity = dict(workload=workload, clients=n, candidates=d if d else "",
                    case=case, repetition=rep)
    summary = dict(**identity, expected=expected, output=actual, batch_size=batch,
                   holder_peak_rss_kib=max(c['client_peak_rss_kib'] for c in clients),
                   ingress_s=ingress_s, server_wall_s=server_s, e2e_s=finished - start,
                   client_cpu_avg_ns=statistics.mean(c["client_cpu_ns"] for c in clients),
                   client_cpu_max_ns=max(c["client_cpu_ns"] for c in clients),
                   client_app_bytes=clients[0]["app_bytes_sent"])
    if release_time is not None:
        summary["release_to_exit_s"] = finished - release_time
    for metric in ("prep_s", "online_s", "reveal_s", "vm_setup_s", "prep_rounds",
                   "online_rounds", "peak_rss_kib", "reported_global_mb"):
        summary[metric] = max(s[metric] for s in servers)
    for metric in ("prep_sent_mb", "online_sent_mb"):
        summary[metric] = sum(s[metric] for s in servers)
    return summary, [dict(**identity, **c) for c in clients], [
        dict(**identity, party=p, **s) for p, s in enumerate(servers)]


def write_rows(stream, rows):
    writer = csv.DictWriter(stream, fieldnames=list(rows[0]), lineterminator="\n")
    if stream.tell() == 0:
        writer.writeheader()
    writer.writerows(rows)
    stream.flush()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--mp-spdz", type=Path, required=True)
    parser.add_argument("--binary", type=Path, help="default: MP-SPDZ/semi2k-party.x")
    parser.add_argument("--output", type=Path, required=True, help="new CSV directory")
    parser.add_argument("--clients", type=int, nargs="+", default=[4, 8, 16])
    parser.add_argument("--candidates", type=int, nargs="+", default=[4, 8])
    parser.add_argument("--repetitions", type=int, default=3)
    parser.add_argument("--ready-clients", action="store_true",
                        help="synchronize independent, already-started holders at submission")
    parser.add_argument("--batch-size", type=int, default=1000)
    args = parser.parse_args()
    if args.repetitions < 1 or args.batch_size < 1 or min(args.clients) < 1 or min(args.candidates) < 2:
        parser.error("repetitions, batch size and clients must be positive, with at least two candidates")
    if len(os.sched_getaffinity(0)) > 12:
        parser.error("limit the run to at most 12 assigned cores with taskset")
    mp = args.mp_spdz.resolve()
    binary = (args.binary or mp / "semi2k-party.x").resolve()
    if not binary.is_file():
        parser.error(f"VM missing: {binary}")
    # Keep fixture inputs, private shares and server state out of the results directory.
    os.umask(0o077)
    args.output.mkdir(parents=True, exist_ok=True)
    paths = [args.output / (name + ".csv") for name in ("runs", "clients", "servers")]
    if any(path.exists() for path in paths):
        parser.error("choose a fresh output directory to preserve previous measurements")
    grid = [(w, n, d, "benchmark", r) for r in range(1, args.repetitions + 1)
            for n in args.clients for w, d in
            ([("selection", d) for d in args.candidates] + [("distinct", 0)])]
    grid += [("selection", 4, 4, case, 1) for case in ("tie", "last")]
    grid += [("distinct", 4, 0, case, 1) for case in ("equal", "unique")]
    grid.append(("selection", 4, 4, "binary", 1))
    with tempfile.TemporaryDirectory(prefix="semi2k-") as tmp, ExitStack() as files:
        workspace = Path(tmp)
        certs = provision(workspace)
        streams = [files.enter_context(path.open("x", newline="")) for path in paths]
        for work, n, d, case, rep in grid:
            summary, clients, servers = run_trial(mp, binary, workspace, certs, work, n,
                                                  d, case, rep, args.batch_size, args.ready_clients)
            for stream, rows in zip(streams, ([summary], clients, servers)):
                write_rows(stream, rows)
            print(f"{work} N={n} D={d or '-'} {case} #{rep}: {summary['output']} "
                  f"({summary['e2e_s']:.3f} s)", flush=True)


if __name__ == "__main__":
    main()
