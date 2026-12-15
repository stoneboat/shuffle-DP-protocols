"""Check the separately built Semi2k offline and online executables on fresh data."""
import argparse
import csv
from contextlib import ExitStack
import os
from pathlib import Path
import re
import subprocess
import tempfile
import time

from semi2k import compile_program, prepare_servers, provision
from ingress import stage_inputs
from reference import fixture


def run_pair(framework, run, hosts, program, offline):
    executable = "semi2k-offline.x" if offline else "semi2k-party.x"
    processes = []
    with ExitStack() as stack:
        logs = []
        started = time.perf_counter()
        try:
            for party in range(2):
                log = stack.enter_context(tempfile.TemporaryFile(mode="w+"))
                logs.append(log)
                command = [str(framework / executable), "-N", "2", "-p", str(party),
                           "-ip", str(hosts), "-b", "64", "-e", "-v"]
                if not offline:
                    prefix = run / "ingress" / f"party-{party}" / "Input"
                    command.extend(["-F", "-IF", str(prefix)])
                processes.append(subprocess.Popen(command + [program], cwd=run / f"vm{party}",
                                                  stdout=log, stderr=subprocess.STDOUT))
            while any(p.poll() is None for p in processes):
                if any(p.returncode not in (None, 0) for p in processes):
                    break
                if time.perf_counter() - started > 120:
                    raise TimeoutError(f"{executable} exceeded 120 seconds")
                time.sleep(.001)
        finally:
            for proc in processes:
                if proc.poll() is None:
                    proc.kill()
                proc.wait()
        wall = time.perf_counter() - started
        for log in logs:
            log.seek(0)
        output = [log.read() for log in logs]
    if any(p.returncode != 0 for p in processes):
        raise RuntimeError("\n".join(output))
    return wall, output


def prep_bytes(run):
    """Size of 64-bit arithmetic preprocessing files, including MP-SPDZ file headers."""
    return [sum(p.stat().st_size for p in (run / f"vm{i}" / "Player-Data" / "2-DR-64").iterdir()
                if p.is_file()) for i in range(2)]


def check(framework, workspace, certs, workload):
    n = 4
    d = 4 if workload == "selection" else 0
    program = compile_program(framework, workspace, workload, n, d)
    with tempfile.TemporaryDirectory(dir=workspace) as directory:
        run = Path(directory)
        hosts = prepare_servers(run, workspace, certs)
        offline_s, _ = run_pair(framework, run, hosts, program, offline=True)
        before = prep_bytes(run)
        rows, expected = fixture(workload, n, d)
        stage_inputs(rows, run / "ingress")
        online_s, logs = run_pair(framework, run, hosts, program, offline=False)
        after = prep_bytes(run)
    results = re.findall(r"^RESULT (-?\d+)$", "\n".join(logs), re.M)
    if results != [str(expected)] or any(a >= b for a, b in zip(after, before)):
        raise RuntimeError(f"{program} returned {results}, expected {expected}, "
                           f"preprocessing file bytes {before} -> {after}")
    records = []
    for party, log in enumerate(logs):
        cost = log.split("Actual preprocessing cost of program:", 1)[1]
        triples = int(re.search(r"^\s*(\d+)\s+Triples$", cost, re.M)[1])
        bits = int(re.search(r"^\s*(\d+)\s+Bits$", cost, re.M)[1])
        # A 64-bit arithmetic share occupies eight bytes. Triples hold three.
        if before[party] - after[party] != 8 * (3 * triples + bits):
            raise RuntimeError(f"Party {party} file sizes disagree with the VM consumption counts")
        records.append(dict(workload=workload, clients=n, candidates=d or "", party=party,
                            expected=expected, output=int(results[0]), batch_size=64,
                            offline_pair_wall_s=offline_s, online_pair_wall_s=online_s,
                            prep_file_bytes_before=before[party], prep_file_bytes_after=after[party],
                            triples_consumed=triples, bits_consumed=bits))
    print(f"{program} returned {results[0]}, offline {offline_s:.4f}s, online {online_s:.4f}s")
    return records


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--mp-spdz", required=True, type=Path, help="native build directory")
    parser.add_argument("--csv", type=Path, help="write the per-party evidence to this file")
    args = parser.parse_args()
    if len(os.sched_getaffinity(0)) > 12:
        parser.error("limit the run to at most 12 assigned cores with taskset")
    framework = args.mp_spdz.resolve()
    with tempfile.TemporaryDirectory(prefix="semi2k-file-check-") as directory:
        workspace = Path(directory)
        (workspace / "Programs" / "Source").mkdir(parents=True)
        certs = provision(workspace)
        records = [record for workload in ("selection", "distinct")
                   for record in check(framework, workspace, certs, workload)]
    if args.csv:
        args.csv.parent.mkdir(parents=True, exist_ok=True)
        with args.csv.open("x", newline="") as handle:
            writer = csv.DictWriter(handle, fieldnames=records[0], lineterminator="\n")
            writer.writeheader()
            writer.writerows(records)


if __name__ == "__main__":
    main()
