"""Build and run two MP-SPDZ Semi2k parties and parse their VM counters."""
from contextlib import ExitStack
import os
from pathlib import Path
import re
import signal
import socket
import subprocess
import sys
import time

PACKAGE = Path(__file__).resolve().parents[1]
sys.path[:0] = [str(PACKAGE / "client"), str(PACKAGE / "programs"), str(PACKAGE.parents[1] / "scripts")]
from fixtures.noise import lcb_word_bits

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
                    noise_owner=None, distinct_method="byte_presence", lcb_bits=None):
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
