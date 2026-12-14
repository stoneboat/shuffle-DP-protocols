#!/usr/bin/env python3
"""Recompute Tables 1–3 and Figure 7 from the paper's merged CSVs with Python 3.9+.

Run from the repository root. Use --fresh for a new full sweep. That mode checks
consistency and prints results without requiring the original rounded timings.
This program reads existing results. It does not run benchmarks or prove privacy.
"""
import argparse
import csv
import json
import math
from collections import defaultdict
from pathlib import Path
from statistics import mean

WORK = ("gausssum", "select", "distinct", "lcb")
SIZES = tuple(2 ** p for p in range(3, 11))
MODES = ("unbal", "min_max_in")
SAMPLE = tuple((w, n) for n in (128, 1024) for w in WORK)
# Printed targets in the paper, in the orders above.
T1 = [(144, 134), (52, 46), (44, 40), (346, 326)]
T2 = [(3.77, 1.62, 2.32), (3.95, 3.05, 1.29), (3.79, 7.53, .50),
      (79.97, 17.43, 4.59), (29.16, 14.40, 2.03), (29.40, 24.66, 1.19),
      (30.41, 67.53, .45), (667.14, 166.50, 4.01)]
T3 = [(.222, .000032, .000964, 1.659, 3.724, 12.745),
      (.566, .000029, .000960, 4.067, 10.132, 484.872),
      (.213, .000028, .001114, 12.843, 3.727, 69.476),
      (.576, .000027, .001038, 34.546, 52.490, 3674.018)]
F7 = [(.18, .09, .87, .33), (.21, .09, 1.45, .35), (.40, .09, 3.67, .35),
      (.92, .74, 8.61, 6.53), (.77, .25, 6.55, 2.47), (1.30, .25, 11.54, 2.58),
      (3.33, .25, 31.21, 2.77), (7.77, 6.12, 73.82, 55.25)]


def check(test, message):
    if not test:
        raise ValueError(message)


def read(root, name, count):
    with (root / (name + ".csv")).open(newline="", encoding="utf-8") as f:
        rows = list(csv.DictReader(f))
    check(len(rows) == count, f"{name} has {len(rows)} rows, expected {count}")
    return rows


def group(rows, *keys):
    result = defaultdict(list)
    for r in rows:
        result[tuple(r[k] for k in keys)].append(r)
    return result


def one(rows, *keys):
    groups = group(rows, *keys)
    for key, records in groups.items():
        check(len(records) == 1, f"Duplicate {key}")
    return {key: records[0] for key, records in groups.items()}


def numeric(r, key):
    v = float(r[key])
    check(math.isfinite(v) and v >= 0, f"Invalid value in {key}")
    return v


def analyzer(r):
    return sum(numeric(r, "evaluator_" + s + "_s")
               for s in ("decrypt", "aggregate", "decode", "evaluate"))


def population(rows, n, key="client_id"):
    check(sorted(int(r[key]) for r in rows) == list(range(n)),
          f"Wrong or duplicate {key} in {rows[0]['source_run'] if rows else 'missing group'}")


def check_fixtures(directory, releases):
    from fixtures.comparison import Fixture

    failures = []
    for fid, (workload, n, output) in releases.items():
        path = directory / (fid + ".txt")
        if not path.is_file():
            failures.append(f"{fid} missing")
            continue
        try:
            saved = Fixture.read(path)
        except ValueError as error:
            failures.append(str(error))
            continue
        expected_d = {"selection": 8, "lcb": 2}.get(workload, 0)
        if (saved.workload, len(saved.rows), saved.dimension, saved.bit_width) != (workload, n, expected_d, 8):
            failures.append(f"{fid} parameters differ")
        elif saved.expected != json.loads(output):
            failures.append(f"{fid} release differs")
    check(not failures, "Fixture issues\n" + "\n".join(failures))
    print("Fixture releases agree. Original file identity requires archived hashes.")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("directory", type=Path, default=Path("outputs/merged"), nargs="?")
    parser.add_argument("--fresh", action="store_true", help="skip the printed-number comparison")
    parser.add_argument("--fixtures", type=Path, help="also compare local inputs to saved releases, from the repo root")
    args = parser.parse_args()
    root = args.directory
    are = one(read(root, "are_online", 64), "circuit", "clients", "partition")
    setup = one(read(root, "are_setup", 64), "source_run", "job_id")
    clients = group(read(root, "are_clients", 16320), "source_run", "job_id")
    mpc = one(read(root, "mpc_runs", 64), "fixture_id", "network")
    m_clients = group(read(root, "mpc_clients", 16320), "fixture_id", "network", "job_id")
    m_servers = group(read(root, "mpc_servers", 128), "fixture_id", "network", "job_id")
    fhe = one(read(root, "fhe_preflight", 32), "fixture_id")
    f_clients = group(read(root, "fhe_clients", 8160), "fixture_id", "job_id")
    f_setup = one(read(root, "fhe_setup", 8), "source_run", "job_id")
    summary, releases, runs = {}, {}, set()
    for work in WORK:
        for n in SIZES:
            paired = [are[work, str(n), mode] for mode in MODES]
            fid = paired[0]["fixture_id"]
            workload = "selection" if work == "select" else work
            check(fid and fid not in releases and Path(fid).name == fid, f"Missing or reused fixture at {work} {n}")
            result = paired[0]["output"]
            releases[fid] = (workload, n, result)
            for mode, r in zip(MODES, paired):
                key = r["source_run"], r["job_id"]
                check(key in setup and key not in runs, f"Setup mismatch {key}")
                runs.add(key)
                check(r["expected"] == r["output"] == result and r["fixture_id"] == fid,
                      f"ARE mismatch {key}")
                check(r["client_timer"] == "process_cpu" and r["shares_per_mask"] == "184"
                      and r["label_ot"] == "whole" and r["share_cipher"] == "aegis-128l", key)
                rows = clients[key]
                population(rows, n)
                check(all((c["circuit"], c["n_clients"], c["partition_mode"]) ==
                          (work, str(n), mode) for c in rows), key)
                check(sum(int(c["num_gates"]) for c in rows) == int(rows[0]["circuit_gates"]), key)
                records = sum(int(c["share_messages"]) for c in rows)
                check(records == int(r["records"]) == int(r["input_records"]) + int(r["boundary_records"]), key)
                check(int(r["payload_bytes"]) == records * 90 and
                      int(r["client_to_relay_bytes"]) == records * 94 + 4 * n and
                      int(r["relay_to_evaluator_bytes"]) == records * 94 + 4, key)
                uploads = [int(c["wire_total_bytes"]) for c in rows]
                check(sum(uploads) == int(r["client_to_relay_bytes"]) + int(r["client_to_evaluator_bytes"])
                      == int(r["total_communication_bytes"]) - int(r["relay_to_evaluator_bytes"]), key)
                cpu = [numeric(c, "client_cpu_s") for c in rows]
                summary[work, n, mode] = (max(cpu), max(uploads), mean(cpu), mean(uploads))
            for network in ("lan", "wan"):
                m = mpc[fid, network]
                key = fid, network, m["job_id"]
                check(m["expected"] == m["output"] == result and m["workload"] == workload
                      and int(m["clients"]) == n, key)
                population(m_clients[key], n)
                population(m_servers[key], 2, "party")
                avg = mean(int(c["client_cpu_ns"]) for c in m_clients[key])
                check(math.isclose(avg, numeric(m, "client_cpu_avg_ns"), abs_tol=1e-5), key)
                for phase in ("prep_s", "online_s"):
                    check(numeric(m, phase) == max(numeric(s, phase) for s in m_servers[key]), key)
            f = fhe[(fid,)]
            key = fid, f["job_id"]
            check(f["reference"] == f["observed"] == result and f["workload"] == workload
                  and int(f["clients"]) == n and (f["source_run"], f["job_id"]) in f_setup, key)
            population(f_clients[key], n)
            check(abs(mean(numeric(c, "encrypt_s") for c in f_clients[key])
                      - numeric(f, "client_enc_avg_s")) <= 1.01e-9, key)
    print("PASS — 32 shared fixture IDs, 160 checked release rows, 40,800 client rows")
    mismatches = []

    def show(title, labels, rows, targets, precision):
        print("\n" + title)
        check(len(rows) == len(targets) == len(labels), title)
        for label, values, target in zip(labels, rows, targets):
            check(len(values) == len(target) == len(precision), title)
            printed = [f"{v:.{p}f}" for v, p in zip(values, precision)]
            print(f"{label:16}", *printed)
            if not args.fresh and tuple(map(float, printed)) != target:
                mismatches.append((title, label, target, printed))

    ratios = []
    for w in WORK:
        u, b = (summary[w, 1024, mode] for mode in MODES)
        ratios.append((u[0] / b[0], u[1] / b[1]))
    show("Table 1   max / max   CPU, upload", WORK, ratios, T1, (0, 0))
    t2, t3, fig, labels, cross = [], [], [], [], []
    for w, n in SAMPLE:
        u, b = (are[w, str(n), mode] for mode in MODES)
        tu, tb = (numeric(r, "online_wall_seconds") for r in (u, b))
        labels.append(f"{w} {n}")
        t2.append((tu, tb, tu / tb))
        fig.append((numeric(b, "relay_permute_s"), numeric(u, "relay_permute_s"), analyzer(b), analyzer(u)))
        if w in ("select", "distinct"):
            cross.append(labels[-1])
            m, f = mpc[b["fixture_id"], "wan"], fhe[(b["fixture_id"],)]
            t3.append((summary[w, n, "min_max_in"][2], numeric(m, "client_cpu_avg_ns") / 1e9,
                       numeric(f, "client_enc_avg_s"), fig[-1][0] + fig[-1][2],
                       numeric(m, "prep_s") + numeric(m, "online_s"),
                       numeric(f, "eval_s") + numeric(f, "decrypt_s")))
    show("Table 2   unbalanced s, balanced s, speedup", labels, t2, T2, (2, 2, 2))
    show("Table 3   client s then server phase s, each ARE, WAN MPC, TFHE",
         cross, t3, T3, (3, 6, 6, 3, 3, 3))
    show("Figure 7   permutation B/U, analyzer B/U in seconds", labels, fig, F7, (2, 2, 2, 2))
    check(not mismatches, f"Printed-value mismatches {mismatches}")
    print("\nFresh sweep, printed comparisons skipped." if args.fresh else
          "\nPASS — all 88 printed values match the paper.")
    if args.fixtures:
        check_fixtures(args.fixtures, releases)


if __name__ == "__main__":
    try:
        main()
    except (KeyError, OSError, ValueError) as error:
        raise SystemExit(f"FAIL — {error}")
