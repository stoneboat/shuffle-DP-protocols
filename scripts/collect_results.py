"""Merge the latest Phoenix jobs in a sweep into one CSV per measurement table."""
import argparse
from collections import defaultdict
from pathlib import Path

import pandas as pd


SRC = Path(__file__).resolve().parents[1] / "src"


def collect(src, first_job):
    tables = defaultdict(list)

    def add(name, path, job):
        if not path.is_file() or not path.stat().st_size:
            raise ValueError(f"Missing or empty {path}")
        frame = pd.read_csv(path, dtype=str, keep_default_na=False)
        if frame.empty:
            raise ValueError(f"Empty {path}")
        frame["job_id"] = job
        frame["source_run"] = path.parent.name
        tables[name].append(frame)
        return frame

    # A retry supersedes a job as a unit. Never combine clients from two attempts.
    root = src / "are-protocol-network/benchmark/phoenix-multinode"
    latest = {}
    for run in root.glob("*-r01-*"):
        key, _, job = run.name.rpartition("-")
        if job.isdecimal() and int(job) >= first_job and "bitonic" not in key:
            latest[key] = max(int(job), latest.get(key, 0))
    for key, job in sorted(latest.items()):
        run = root / f"{key}-{job}"
        online = add("are_online", run / "online.csv", job).iloc[0]
        clients = add("are_clients", run / "clients.csv", job)
        add("are_setup", run / "setup.csv", job)
        if (online.client_timer != "process_cpu" or online.share_cipher != "aegis-128l"
                or online.expected != online.output or len(clients) != int(online.clients)
                or set(clients.client_id.astype(int)) != set(range(int(online.clients)))):
            raise ValueError(f"Check run {run}")

    root = src / "mpc-baseline/benchmark/phoenix"
    for work in ("gausssum", "selection", "distinct", "lcb"):
        jobs = [int(p.name) for p in root.glob("[0-9]*") if p.name.isdecimal()
                and int(p.name) >= first_job and (p / work).is_dir()]
        if jobs:
            job = max(jobs)
            for table in ("runs", "servers", "clients"):
                add("mpc_" + table, root / str(job) / work / (table + ".csv"), job)

    root = src / "fhe-baseline/benchmark/phoenix"
    seen = set()
    for job in sorted((int(p.name[5:]) for p in root.glob("tfhe-*") if p.name[5:].isdecimal()), reverse=True):
        if job < first_job:
            continue
        run = root / f"tfhe-{job}"
        path = run / "preflight.csv"
        n = pd.read_csv(path, nrows=1).iloc[0].clients
        if n in seen:
            continue
        seen.add(n)
        for table in ("preflight", "setup", "clients"):
            add("fhe_" + table, run / (table + ".csv"), job)

    return {name: pd.concat(parts, ignore_index=True) for name, parts in tables.items()}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--first-job", required=True, type=int, help="lowest job ID of the new sweep")
    parser.add_argument("--out", type=Path, default=Path("outputs/merged"))
    args = parser.parse_args()
    tables = collect(SRC, args.first_job)
    if not tables:
        parser.error("No runs found in this job range")
    args.out.mkdir(parents=True, exist_ok=False)
    for name, frame in tables.items():
        frame.to_csv(args.out / (name + ".csv"), index=False)
        print(f"{name}: {len(frame)} rows")


if __name__ == "__main__":
    main()
