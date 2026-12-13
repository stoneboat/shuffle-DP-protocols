"""Benchmark two Semi2k servers and external one-message-per-server clients on Linux."""
import argparse
from contextlib import ExitStack
import csv
from itertools import product
import json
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
sys.path[:0] = [str(PACKAGE / "client"), str(PACKAGE / "programs"), str(PACKAGE.parents[1] / "scripts")]
from fixtures.comparison import FORMAT, PREVIOUS_LCB_FORMAT, Fixture, WORKLOADS, fixture_path
from fixtures.noise import lcb_scale, lcb_word_bits
from ingress import stage_inputs, stage_ready_inputs
from network import Network, RTT_MS, calibrate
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


def compile_program(framework, workspace, workload, n, d, *, bit_width=8, noise_bits=8,
                    noise_owner=None, distinct_method="bitonic_sort", lcb_bits=None):
    parameters = [n]
    if workload == "selection":
        parameters.append(d)
    elif workload == "gausssum":
        parameters.extend([bit_width, noise_bits])
    elif workload == "lcb":
        parameters.extend([d, bit_width, lcb_bits or lcb_word_bits(n, d + d * d, bit_width)])
    if workload == "gausssum" and noise_owner is None:
        noise_owner = 0
    if workload == "distinct":
        parameters.extend([noise_owner if noise_owner is not None else "fixed", distinct_method])
    elif noise_owner is not None and workload != "lcb":
        parameters.append(noise_owner)
    args = list(map(str, parameters))
    name = "-".join([workload, *args])
    schedule = workspace / "Programs" / "Schedules" / (name + ".sch")
    if not schedule.exists():
        subprocess.run([sys.executable, str(framework / "compile.py"), "-R", "64",
                        str(PACKAGE / "programs" / (workload + ".mpc")), *args],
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


def execute_servers(binary, name, run, hosts, batch_size, timeout=180):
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
            deadline = time.monotonic() + timeout
            while any(proc.poll() is None for proc in processes):
                if any(proc.returncode not in (None, 0) for proc in processes):
                    break
                if time.monotonic() >= deadline:
                    raise TimeoutError(f"Semi2k exceeded the {timeout} s per-run limit")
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
    exit_codes = [proc.returncode for proc in processes]
    if any(code != 0 for code in exit_codes):
        raise RuntimeError(f"Semi2k VM exit codes {exit_codes}\n" + "\n".join(logs))
    outputs = re.findall(r"^RESULT (-?\d+(?:,-?\d+)*)$", "\n".join(logs), re.M)
    if len(outputs) != 1:
        raise RuntimeError(f"Expected a single printed release, found {outputs!r}")
    stats = [parse_server(log) for log in logs]
    for party, record in enumerate(stats):
        record["peak_rss_kib"] = int((run / f"rss{party}").read_text())
    values = [int(value) for value in outputs[0].split(",")]
    output = values[0] if len(values) == 1 else values
    return output, stats, finished - start, finished


def run_trial(framework, binary, workspace, certs, workload, n, d, case, rep, batch,
              ready_clients=False, *, bit_width=8, noise_bits=8, noise_owner=0, shared_path=None,
              distinct_method="bitonic_sort", network=Network()):
    noise_source = ""
    lcb_bits = None
    local_lcb = workload == "lcb" and shared_path is None and case == "benchmark"
    if shared_path is None:
        rows, expected = fixture(workload, n, d, "private" if local_lcb else case,
                                 bit_width=bit_width, noise_owner=noise_owner)
        if workload == "lcb":
            noise_source = "private" if local_lcb else "fixed_test"
            lcb_bits = lcb_word_bits(n, d + d * d, bit_width)
        if workload in ("selection", "distinct", "lcb"):
            noise_owner = None
    else:
        shared = Fixture.read(shared_path)
        if (shared.workload, len(shared.rows), shared.dimension) != (workload, n, d):
            raise ValueError(f"Fixture dimensions do not match this trial: {shared_path}")
        if workload in ("gausssum", "lcb") and shared.bit_width != bit_width:
            raise ValueError(f"Fixture bit width does not match this trial: {shared_path}")
        rows, expected, noise_owner = shared.rows, shared.expected, shared.noise_owner
        if workload == "lcb":
            noise_source = "legacy_fixture" if shared.legacy_lcb else "supplied"
            lcb_bits = shared.lcb_bits
            width = d + d * d
            rows = [row + shared.noise[t * width:(t + 1) * width] for t, row in enumerate(rows)]
            noise_owner = None
        else:
            rows[noise_owner] = rows[noise_owner] + shared.noise
    name = compile_program(framework, workspace, workload, n, d, bit_width=bit_width,
                           noise_bits=noise_bits, noise_owner=noise_owner, distinct_method=distinct_method,
                           lcb_bits=lcb_bits)
    with tempfile.TemporaryDirectory(dir=workspace, prefix="trial-") as folder, ExitStack() as links:
        run = Path(folder)
        hosts = prepare_servers(run, workspace, certs)
        meter = links.enter_context(network.connect(run, hosts))
        start = time.perf_counter()
        release_time = None
        if ready_clients:
            clients, release_time = stage_ready_inputs(rows, run / "ingress", lcb_data_bits=bit_width if local_lcb else None)
        else:
            clients = stage_inputs(rows, run / "ingress", lcb_data_bits=bit_width if local_lcb else None)
        ingress_finished = time.perf_counter()
        actual, servers, server_s, finished = execute_servers(
            binary, name, run, meter.hostfiles if meter else hosts, batch,
            timeout=1800 if network.name == "wan" else 180)
    if meter and min(meter.sent_bytes) <= 0:
        raise RuntimeError("missing inter-server traffic in one or both directions")
    if local_lcb and (not isinstance(actual, list) or len(actual) != n * (d + d * d)):
        raise RuntimeError("incorrect private LCB release length")
    if expected is not None and actual != expected:
        raise RuntimeError(f"{name}/{case}: expected {expected}, got {actual}")
    identity = dict(workload=workload, clients=n, candidates=d if workload == "selection" else "",
                    distinct_circuit=distinct_method if workload == "distinct" else "",
                    lcb_noise_ownership="per_round" if workload == "lcb" else "",
                    lcb_noise_source=noise_source,
                    lcb_noise_bits=lcb_bits or "",
                    lcb_noise_scale=lcb_scale(n, d + d * d, bit_width) if noise_source in ("private", "supplied") else "",
                    case=case, repetition=rep, lcb_dimension=d if workload == "lcb" else "",
                    bit_width=bit_width if workload in ("gausssum", "lcb") else "",
                    noise_owner=noise_owner if noise_owner is not None else "",
                    requested_noise_bits=noise_bits if workload == "gausssum" else "")
    identity["fixture_id"] = shared_path.stem if shared_path else ""
    identity.update(network.columns())
    client_bytes = [c["app_bytes_sent"] for c in clients]
    summary = dict(**identity, expected=json.dumps(expected), output=json.dumps(actual), batch_size=batch,
                   holder_peak_rss_kib=max(c['client_peak_rss_kib'] for c in clients),
                   ingress_s=ingress_finished - start, server_wall_s=server_s, e2e_s=finished - start,
                   client_cpu_avg_ns=statistics.mean(c["client_cpu_ns"] for c in clients),
                   client_cpu_max_ns=max(c["client_cpu_ns"] for c in clients),
                   client_app_bytes=client_bytes[0], client_app_bytes_total=sum(client_bytes),
                   client_app_bytes_max=max(client_bytes))
    if release_time is not None:
        summary["ready_ingress_s"] = ingress_finished - release_time
        summary["release_to_exit_s"] = finished - release_time
    summary["peer_tcp_bytes"] = sum(meter.sent_bytes) if meter else None
    for metric in ("vm_s", "prep_s", "online_s", "reveal_s", "inputs_compute_s", "vm_setup_s", "prep_rounds",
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
    parser.add_argument("--fixture-dir", type=Path,
                        help="shared fixtures for the requested workloads, sizes and repetitions")
    parser.add_argument("--workloads", nargs="+", choices=WORKLOADS, default=WORKLOADS[:2])
    parser.add_argument("--clients", type=int, nargs="+", default=[4, 8, 16])
    parser.add_argument("--candidates", type=int, nargs="+", default=[4, 8])
    parser.add_argument("--distinct-methods", nargs="+", choices=("bitonic_sort", "byte_presence"),
                        default=["bitonic_sort", "byte_presence"])
    parser.add_argument("--lcb-dimension", type=int, default=2)
    parser.add_argument("--bit-width", type=int, default=8, help="unsigned input width for Gaussian sum and LCB")
    parser.add_argument("--noise-bits", type=int, default=8, help="requested Gaussian noise width")
    parser.add_argument("--noise-owner", type=int, default=0, help="Gaussian noise owner in standalone mode")
    parser.add_argument("--repetitions", type=int, default=3)
    parser.add_argument("--ready-clients", action="store_true",
                        help="synchronize independent, already-started holders at submission")
    parser.add_argument("--batch-size", type=int, default=1000)
    parser.add_argument("--networks", nargs="+", choices=RTT_MS, default=["local"],
                        help="inter-server link(s): local (direct), control (proxy), lan or wan")
    args = parser.parse_args()
    if args.repetitions < 1 or args.batch_size < 1 or min(args.clients) < 1 or min(args.candidates) < 2:
        parser.error("repetitions, batch size and clients must be positive, with at least two candidates")
    if "gausssum" in args.workloads and min(args.clients) < 2:
        parser.error("Gaussian sum requires at least two clients")
    if any(workload in args.workloads for workload in ("gausssum", "lcb")):
        if ("gausssum" in args.workloads and not args.fixture_dir and not 0 <= args.noise_owner < min(args.clients)) or not 1 <= args.bit_width <= 30:
            parser.error("choose an existing noise owner and an input width from 1 to 30")
    if not 1 <= args.noise_bits <= 62 or args.lcb_dimension < 1:
        parser.error("Gaussian noise width must be 1 to 62 and the LCB dimension must be positive")
    if len(os.sched_getaffinity(0)) > 12:
        parser.error("limit the run to at most 12 assigned cores with taskset")
    mp = args.mp_spdz.resolve()
    binary = (args.binary or mp / "semi2k-party.x").resolve()
    if not binary.is_file():
        parser.error(f"VM missing: {binary}")
    dimensions = {"selection": args.candidates, "distinct": [0], "gausssum": [0],
                  "lcb": [args.lcb_dimension]}
    grid = [(w, n, d, "benchmark", r) for r in range(1, args.repetitions + 1)
            for n in args.clients for w in args.workloads for d in dimensions[w]]
    if not args.fixture_dir and "selection" in args.workloads:
        grid += [("selection", 4, 4, case, 1) for case in ("tie", "last", "binary")]
    if not args.fixture_dir and "distinct" in args.workloads:
        grid += [("distinct", 4, 0, case, 1) for case in ("equal", "unique")]
    if not args.fixture_dir and "gausssum" in args.workloads:
        grid += [("gausssum", min(args.clients), 0, case, 1) for case in ("lower-clamp", "upper-clamp")]
    if not args.fixture_dir and "lcb" in args.workloads:
        grid.append(("lcb", 3, args.lcb_dimension, "negative", 1))
    shared_paths = {}
    if args.fixture_dir:
        for work, n, d, _, rep in grid:
            path = fixture_path(args.fixture_dir, work, n, d, rep)
            if work == "lcb" and not path.is_file():
                for version in (PREVIOUS_LCB_FORMAT, FORMAT):
                    legacy = fixture_path(args.fixture_dir, work, n, d, rep, lcb_format=version)
                    if legacy.is_file():
                        print(f"Replaying the LCB fixture at its older filename: {legacy}", file=sys.stderr)
                        path = legacy
                        break
            if not path.is_file():
                parser.error(f"missing shared fixture: {path}")
            shared_paths[work, n, d, rep] = path
    # Keep fixture inputs, private shares and server state out of the results directory.
    os.umask(0o077)
    args.output.mkdir(parents=True, exist_ok=True)
    paths = [args.output / (name + ".csv") for name in ("runs", "clients", "servers")]
    if any(path.exists() for path in paths):
        parser.error("choose a fresh output directory to preserve previous measurements")
    with tempfile.TemporaryDirectory(prefix="semi2k-") as tmp, ExitStack() as files:
        workspace = Path(tmp)
        certs = provision(workspace)
        networks = [calibrate(workspace, name) for name in dict.fromkeys(args.networks)]
        for link in networks:
            if link.echo_ms is not None:
                target = RTT_MS[link.name]
                print(f"{link.name} target RTT {target} ms, measured echo {link.echo_ms:.4f} ms", flush=True)
                if target and abs(link.echo_ms - target) > 0.1 * target:
                    print(f"Warning: {link.name} RTT differs from target by over 10%", file=sys.stderr)
        streams = [files.enter_context(path.open("x", newline="")) for path in paths]
        for work, n, d, case, rep in grid:
            methods = dict.fromkeys(args.distinct_methods) if work == "distinct" else [None]
            offset = (rep - 1) % len(networks)
            for method, network in product(methods, networks[offset:] + networks[:offset]):
                summary, clients, servers = run_trial(mp, binary, workspace, certs, work, n,
                                                      d, case, rep, args.batch_size, args.ready_clients,
                                                      bit_width=args.bit_width, noise_bits=args.noise_bits,
                                                      noise_owner=args.noise_owner,
                                                      shared_path=shared_paths.get((work, n, d, rep)),
                                                      distinct_method=method, network=network)
                for stream, rows in zip(streams, ([summary], clients, servers)):
                    write_rows(stream, rows)
                print(f"{network.name} {work} {method or ''} N={n} D={d or '-'} {case} #{rep}: {summary['output']} "
                      f"({summary['e2e_s']:.3f} s)", flush=True)


if __name__ == "__main__":
    main()
