"""Preview or submit paired ARE fixture runs on Phoenix CPU nodes."""
import argparse
import os
from pathlib import Path
import shlex
import subprocess
import sys

from multinode import nodes_needed

NETWORK = Path(__file__).resolve().parent
ROOT = NETWORK.parents[1]
sys.path.insert(0, str(ROOT / "scripts"))
from fixtures.comparison import fixture_path

SIZES = (8, 16, 32, 64, 128, 256, 512, 1024)
CASES = {
    "gausssum": ("gausssum", 0, ()),
    "selection": ("selection", 8, ()),
    "byte_presence": ("distinct", 0, ("byte_presence",)),
    "lcb": ("lcb", 2, ()),
    "bitonic_sort": ("distinct", 0, ("bitonic_sort",)),
}
DEFAULT_CASES = ("gausssum", "selection", "byte_presence", "lcb")


def request(case, clients, cpus, partition, limit, account):
    work, dimension, method = CASES[case]
    large = case in ("bitonic_sort", "lcb") and clients >= 512
    pool = partition or ("cpu-medium" if large else "cpu-small")
    memory = "360G" if large else "128G"
    nodes = nodes_needed(clients, cpus)
    fixture = fixture_path(ROOT / "benchmark-inputs/shepherd-v1", work, clients, dimension, 1)
    # Disjoint 2N+1-port ranges for the grid, even when ranks share a host.
    port = (10000 + len(CASES) * sum(2 * n + 1 for n in SIZES if n < clients)
            + list(CASES).index(case) * (2 * clients + 1))
    return ["sbatch", "--parsable", f"--account={account}",
            "--qos=inferno", f"--partition={pool}", f"--nodes={nodes}", f"--ntasks={nodes}",
            "--ntasks-per-node=1", f"--cpus-per-task={cpus}", f"--mem={memory}",
            f"--time={limit}", f"--job-name=multi-{case}-n{clients}",
            "exp.slurm", str(fixture), str(port), *method]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--clients", type=int, nargs="+", choices=SIZES, default=[8])
    parser.add_argument("--circuits", nargs="+", choices=CASES, default=DEFAULT_CASES)
    parser.add_argument("--partition", choices=["cpu-small", "cpu-medium"])
    parser.add_argument("--cpus", type=int, choices=[24, 32], default=24)
    parser.add_argument("--time", default="01:00:00")
    parser.add_argument("--account", default="gts-vzikas3")
    action = parser.add_mutually_exclusive_group()
    action.add_argument("--test-only", action="store_true", help="ask Slurm for estimated start times")
    action.add_argument("--submit", action="store_true", help="submit the requested cases once")
    args = parser.parse_args()
    os.chdir(NETWORK)
    cases = [(case, n, request(case, n, args.cpus, args.partition, args.time, args.account))
             for n in dict.fromkeys(args.clients) for case in dict.fromkeys(args.circuits)]
    if args.submit or args.test_only:
        Path("logs").mkdir(exist_ok=True)
    if args.submit:
        Path("benchmark").mkdir(exist_ok=True)
        for exe in ("setup", "client", "evaluator", "relay"):
            if not os.access(Path("bin") / exe, os.X_OK):
                parser.error(f"Build the network programs first (missing bin/{exe}).")
        for _, _, cmd in cases:
            fixture = Path(cmd[cmd.index("exp.slurm") + 1])
            if not fixture.is_file():
                parser.error(f"Missing shared fixture {fixture}")
        active = subprocess.check_output(["squeue", "--me", "--array", "--noheader", "--format=%i"], text=True)
        if len(active.splitlines()) + len(cases) > 50:
            parser.error("This submission would exceed 50 jobs. Select fewer cases.")
    failed = False
    for case, n, cmd in cases:
        if args.test_only:
            cmd[1] = "--test-only"
        print(shlex.join(cmd), flush=True)
        if args.submit or args.test_only:
            result = subprocess.run(cmd, text=True, stdout=subprocess.PIPE)
            if result.returncode:
                failed = True
                if args.submit:
                    break
                continue
            if args.submit:
                job = result.stdout.strip().split(";")[0]
                if not job.isdecimal():
                    parser.error(f"Unexpected job ID. Check squeue before retrying: {result.stdout}")
                with Path("benchmark/phoenix-multinode.tsv").open("a") as ledger:
                    ledger.write(f"{case}-n{n}\t{job}\n")
                print(f"{case}-n{n} submitted as {job}", flush=True)
            elif result.stdout:
                print(result.stdout.strip())
    return int(failed)


if __name__ == "__main__":
    sys.exit(main())
