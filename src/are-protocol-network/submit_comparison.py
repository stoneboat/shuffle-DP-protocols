import argparse
import csv
import fcntl
import os
from pathlib import Path
import subprocess
import sys


NETWORK = Path(__file__).resolve().parent
ROOT = NETWORK.parents[1]
sys.path.insert(0, str(ROOT / "scripts"))
from fixtures.comparison import LCB_FORMAT, fixture_path


SIZES = (8, 16, 32, 64, 128, 256, 512, 1024)
WORKLOADS = (
    ("gausssum", 0, ()),
    ("selection", 8, ()),
    ("distinct", 0, ("bitonic_sort",)),
    ("distinct", 0, ("byte_presence",)),
    ("lcb", 2, ()),
)


def main():
    parser = argparse.ArgumentParser(description="Submit one Phoenix job per ARE workload and client count.")
    parser.add_argument("--account", default="gts-vzikas3")
    parser.add_argument("--share-encryption", choices=("common-key", "sealed-box"),
                        default=os.environ.get("ARE_SHARE_ENCRYPTION", "common-key"))
    args = parser.parse_args()
    if args.share_encryption not in ("common-key", "sealed-box"):
        parser.error("ARE_SHARE_ENCRYPTION must be common-key or sealed-box")
    os.chdir(NETWORK)
    if args.share_encryption == "common-key":
        setup = Path("bin/setup")
        if not os.access(setup, os.X_OK):
            parser.error("Build the ARE network programs before submitting the grid (missing bin/setup).")
        configured = subprocess.run([setup, "--print-default-share-cipher"], capture_output=True, text=True)
        if configured.returncode or configured.stdout.strip() != "aegis-128l":
            parser.error("Rebuild the ARE network programs with libsodium >= 1.0.19 before submitting AEGIS jobs.")
    fixtures = ROOT / "benchmark-inputs" / "shepherd-v1"
    subprocess.run([sys.executable, ROOT / "scripts/comparison_fixtures.py", "--out", fixtures,
                    "--reuse", "--workloads", "gausssum", "selection", "distinct", "lcb",
                    "--clients", *map(str, SIZES), "--repetitions", "1", "--candidates", "8",
                    "--lcb-dimension", "2", "--bit-width", "8", "--noise-owner", "0"], check=True)
    cipher = "aegis128l" if args.share_encryption == "common-key" else "sealed-box"
    ledger_name = f"five-paired-{cipher}-24cpu-whole.tsv"
    jobs = Path("benchmark/phoenix") / ledger_name
    jobs.parent.mkdir(parents=True, exist_ok=True)
    Path("logs").mkdir(exist_ok=True)
    env = dict(os.environ, SHARES="184", ARE_SHARE_ENCRYPTION=args.share_encryption)
    current_fixtures = {fixture_path(fixtures, work, n, d, 1).name
                        for n in SIZES for work, d, _ in WORKLOADS}
    with jobs.open("a+", newline="") as ledger:
        fcntl.flock(ledger, fcntl.LOCK_EX)
        ledger.seek(0)
        submitted = {row["case"] for row in csv.DictReader(ledger, delimiter="\t")
                     if row["fixture"] in current_fixtures}
        writer = csv.writer(ledger, delimiter="\t", lineterminator="\n")
        if ledger.tell() == 0:
            writer.writerow(("case", "clients", "fixture", "partition", "memory_GiB", "job_id"))
            ledger.flush()
        if len(submitted) == len(SIZES) * len(WORKLOADS):
            print(f"All 40 job IDs are already recorded in {jobs}.")
            return 0
        active = subprocess.check_output(["squeue", "--me", "--array", "--noheader", "--format=%i"], text=True)
        slots = max(0, 50 - len(active.splitlines()))
        if not slots:
            print("50 jobs are already in the queue. Run the same command after a slot opens.")
            return 1
        port = 4000
        for n in SIZES:
            for workload, dimension, method in WORKLOADS:
                base_port = port
                port += 2 * n + 1
                case = "-".join((workload, *method, f"n{n}"))
                if workload == "lcb":
                    case = f"{LCB_FORMAT}-n{n}"
                if case in submitted:
                    continue
                if slots == 0:
                    break
                fixture = fixture_path(fixtures, workload, n, dimension, 1)
                memory = 400 if n <= 128 else 740
                allocation = ["--partition=cpu-large"]
                if (method == ("bitonic_sort",) and n >= 512) or (workload == "lcb" and n == 1024):
                    # The relay holds the whole batch in host RAM. Only the large A100 nodes qualify.
                    allocation = ["--partition=gpu-a100", "--gres=gpu:A100:1"]
                    memory = 1980 if method == ("bitonic_sort",) and n == 1024 else 1500
                result = subprocess.run(["sbatch", "--parsable", "--export=ALL", "--account", args.account,
                                         "--qos=inferno", *allocation, "--nodes=1", "--ntasks=1", "--cpus-per-task=24",
                                         f"--mem={memory}G", "--time=48:00:00", f"--job-name=are-{case}",
                                         "exp.slurm", "--fixture", fixture, "both", str(base_port), *method],
                                        env=env, capture_output=True, text=True)
                if result.returncode:
                    print(f"{case}: {result.stderr.strip()}", file=sys.stderr, flush=True)
                    continue
                job = result.stdout.strip().split(";")[0]
                if not job.isdecimal():
                    raise RuntimeError(f"Check squeue for are-{case}; sbatch returned {result.stdout!r}")
                writer.writerow((case, n, fixture.name, "both", memory, job))
                ledger.flush()
                os.fsync(ledger.fileno())
                slots -= 1
                submitted.add(case)
                print(f"{case}: {job}", flush=True)
        print(f"{len(submitted)}/40 recorded in {jobs}. Repeat the command to submit outstanding cases.")
        return int(len(submitted) != 40)


if __name__ == "__main__":
    sys.exit(main())
