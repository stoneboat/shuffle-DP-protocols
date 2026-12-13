"""Launch a single Balanced ARE benchmark after public setup."""
import argparse
import csv
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import time

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "scripts"))
from fixtures.comparison import Fixture
from fixtures.noise import lcb_scale, lcb_word_bits


def wait_until(condition, children, deadline):
    while True:
        for role, child in children.items():
            status = child.poll()
            if status:
                raise RuntimeError(f"{role} exited with status {status}")
        if condition():
            return
        if deadline is not None and time.monotonic() >= deadline:
            raise TimeoutError("Timed out waiting for the protocol processes")
        time.sleep(0.01)


def read_metrics(out, role, prefix):
    lines = [line for line in (out / f"{role}.log").read_text().splitlines()
             if line.startswith(prefix + " ")]
    if len(lines) != 1:
        raise RuntimeError(f"Expected exactly one {prefix} line from {role}")
    print(lines[0], flush=True)
    return dict(field.split("=", 1) for field in lines[0].split()[1:])


def collect_results(out, sync, client_roles, csv_path, public, fixture, fixture_id, placement=None):
    n, circuit, width, partition, _ = (public / "experiment.txt").read_text().split()
    online = read_metrics(out, "analyzer", "ARE_ONLINE")
    evaluator = read_metrics(out, "analyzer", "P3_ANALYZER")
    relay = read_metrics(out, "relay", "P3_RELAY")
    clients = [read_metrics(out, role, "P3_CLIENT") for role in client_roles]
    direct = sum(int(c["direct_bytes"]) for c in clients)
    ingress = int(relay["ingress_wire_bytes"])
    egress = int(relay["egress_wire_bytes"])
    if (any(c.get("client_timer") != "process_cpu" for c in clients)
            or relay.get("ingress_timer") != "process_cpu" or "readers" not in evaluator):
        raise RuntimeError("Rebuild all ARE binaries to collect process CPU timings")
    for key in ("payload_bytes", "records"):
        if sum(int(c[key]) for c in clients) != int(relay[key]) or relay[key] != evaluator[key]:
            raise RuntimeError(f"Client, relay and evaluator {key} disagree")
    if int(evaluator["input_records"]) + int(evaluator["boundary_records"]) != int(relay["records"]):
        raise RuntimeError("Shuffled input and boundary counts disagree with the relay")
    if sum(int(c["relay_wire_bytes"]) for c in clients) != ingress or ingress - egress != 4 * (int(n) - 1):
        raise RuntimeError("Inconsistent framed upload sizes")
    row = {
        "client_timer": "process_cpu", "relay_ingress_timer": relay["ingress_timer"],
        "relay_readers": relay["readers"], "evaluator_readers": evaluator["readers"],
        "evaluator_direct_receive_s": evaluator["direct_receive_s"],
        "circuit": circuit, "clients": n, "bit_width": width, "partition": partition,
        "share_encryption": evaluator["share_encryption"],
        "online_wall_seconds": online["wall_seconds"],
        "records": relay["records"], "payload_bytes": relay["payload_bytes"],
        "input_records": evaluator["input_records"], "boundary_records": evaluator["boundary_records"],
        "relay_ingress_s": relay["ingress_s"], "relay_permute_s": relay["permute_s"],
        "evaluator_decrypt_s": evaluator["decrypt_s"],
        "evaluator_aggregate_s": evaluator["aggregate_s"],
        "evaluator_decode_s": evaluator["decode_s"], "evaluator_evaluate_s": evaluator["evaluate_s"],
        "client_to_relay_bytes": ingress, "relay_to_evaluator_bytes": egress,
        "client_to_evaluator_bytes": direct, "total_communication_bytes": ingress + egress + direct,
    }
    if placement:
        row.update(placement)
    row.update(aggregation=evaluator["aggregation"], shares_per_mask=evaluator["shares_per_mask"],
               label_ot=evaluator["label_ot"], share_cipher=evaluator["share_cipher"],
               evaluator_threads=evaluator["threads"], relay_forward_s=relay["forward_s"],
               relay_worker_limit=relay["worker_limit"])
    if circuit == "distinct":
        row["distinct_circuit"] = (public / "distinct-method.txt").read_text().strip()
    if circuit == "lcb":
        d = fixture.dimension
        row.update(lcb_circuit=evaluator["lcb_circuit"], lcb_dimension=d,
                   lcb_noise_bits=fixture.lcb_bits, lcb_noise_source="supplied",
                   lcb_noise_ownership="per_round", lcb_noise_scale=lcb_scale(int(n), d + d*d, int(width)))
    prefix = "[Evaluator] Output bits:"
    outputs = [line for line in (out / "analyzer.log").read_text().splitlines() if line.startswith(prefix)]
    if len(outputs) != 1:
        raise RuntimeError("Expected exactly one ARE output for the fixture")
    observed = fixture.decode_are_output(outputs[0][len(prefix):].strip())
    if observed != fixture.expected:
        raise RuntimeError(f"{fixture_id}: expected {fixture.expected}, got {observed}")
    row.update(fixture_id=fixture_id, candidates=fixture.dimension if circuit == "select" else 0,
               expected=fixture.expected, output=observed)
    with (out / "online.csv").open("x", newline="") as file:
        writer = csv.DictWriter(file, fieldnames=row, lineterminator="\n")
        writer.writeheader()
        writer.writerow(row)
    with csv_path.open("x") as file:
        for i, role in enumerate(client_roles):
            header, values = (sync / f"{role}.csv").read_text().splitlines()
            extra = {"share_encryption": row["share_encryption"], "are_s": clients[i]["are_s"],
                     "encrypt_s": clients[i]["encrypt_s"]}
            extra["client_compute_s"] = f"{float(extra['are_s']) + float(extra['encrypt_s']):.9f}"
            extra.update(client_timer="process_cpu", client_cpu_s=extra["client_compute_s"])
            extra.update(label_ot=row["label_ot"], share_cipher=row["share_cipher"],
                         client_online_s=clients[i]["online_s"], client_threads=clients[i]["threads"])
            if i == 0:
                file.write(header + "," + ",".join(extra) + "\n")
            file.write(values + "," + ",".join(extra.values()) + "\n")
    for line in outputs:
        print(line, flush=True)


def run(args, fixture, inputs):
    out = args.out.resolve()
    out.mkdir(mode=0o700, parents=True)
    csv_path = out / "clients.csv"
    setup = out / "setup"
    circuit = "select" if fixture.workload == "selection" else fixture.workload
    n = len(fixture.rows)
    if circuit == "lcb":
        d = fixture.dimension
        if fixture.legacy_lcb or fixture.lcb_bits != lcb_word_bits(n, d + d*d, fixture.bit_width):
            raise ValueError("Regenerate the LCB fixture using the current release width")
    owners = fixture.write_are_inputs(inputs)
    command = [args.bin_dir / "setup", "--out", setup, "--circuit", circuit, "--clients", str(n),
               "--K", str(fixture.bit_width), "--D", str(fixture.dimension or 2),
               "--partition", args.fixture_partition, "--input-owners", owners]
    if circuit == "distinct":
        command.extend(["--distinct-method", args.fixture_distinct_method])
    with (out / "setup.log").open("x") as log:
        subprocess.run(command, stdout=log, stderr=subprocess.STDOUT, check=True)
    setup_metrics = read_metrics(out, "setup", "ARE_SETUP")
    with (out / "setup.csv").open("x", newline="") as file:
        writer = csv.writer(file, lineterminator="\n")
        writer.writerow(["setup_wall_seconds"])
        writer.writerow([setup_metrics["wall_seconds"]])
    public = setup / "public"
    if not 1 <= args.port <= 65535 or not 1 <= n <= (65535 - args.port) // 2:
        raise ValueError("Client and shuffler ports exceed the TCP port range")
    sync = out / "sync"
    sync.mkdir()
    port = str(args.port)
    roles = {"relay": [args.bin_dir / "relay", str(n), port],
             "analyzer": [args.bin_dir / "evaluator", "--setup", setup, "--port", port, "-q"]}
    client_roles = [f"client-{c}" for c in range(n)]
    for c, role in enumerate(client_roles):
        bits = inputs / f"{role}.txt"
        if not bits.is_file():
            raise ValueError(f"Missing {bits}")
        roles[role] = [args.bin_dir / "client", "--setup", public, "--port", port,
                       "--id", str(c), "--input-file", bits, "-q"]
    env = dict(os.environ, ARE_BENCHMARK_SYNC=str(sync))
    # Avoid charging idle OpenMP workers for busy-waiting between batches.
    env["OMP_WAIT_POLICY"] = "PASSIVE"
    if args.multi_node:
        import multinode
        placement = multinode.allocation(n)
        deadline = time.monotonic() + args.timeout if args.timeout else None
        info = multinode.run(roles, client_roles, out, sync, env, placement, deadline, wait_until)
        collect_results(out, sync, client_roles, csv_path, public, fixture,
                        args.fixture.stem, info)
        return
    server_env = env.copy()
    if "SLURM_CPUS_PER_TASK" in env:
        cpus = int(env["SLURM_CPUS_PER_TASK"])
        env["OMP_NUM_THREADS"] = str(max(1, (cpus - 2) // n))
        server_env["OMP_NUM_THREADS"] = str(max(1, cpus - 1))
    children = {}
    session_key = os.urandom(16)
    try:
        for role, command in roles.items():
            needs_key = role != "relay"
            with (out / f"{role}.log").open("x") as log:
                child = subprocess.Popen(command, env=server_env if role in ("analyzer", "relay") else env,
                                         stdout=log, stderr=subprocess.STDOUT,
                                         stdin=subprocess.PIPE if needs_key else subprocess.DEVNULL)
            children[role] = child
            if needs_key:
                with child.stdin as pipe:
                    pipe.write(session_key)
        del session_key
        deadline = time.monotonic() + args.timeout if args.timeout != 0 else None
        ready = [sync / f"{role}.ready" for role in ["evaluator", *client_roles]]
        wait_until(lambda: all(path.is_file() for path in ready), children, deadline)
        start_file = sync / "start.tmp"
        with start_file.open("x") as file:
            file.write(str(time.clock_gettime_ns(time.CLOCK_MONOTONIC)) + "\n")
        start_file.rename(sync / "start")
        wait_until(lambda: all(child.poll() is not None for child in children.values()), children, deadline)
        for role, child in children.items():
            if child.returncode:
                raise RuntimeError(f"{role} exited with status {child.returncode}")
    finally:
        for child in children.values():
            if child.poll() is None:
                child.kill()
        for child in children.values():
            child.wait()
    collect_results(out, sync, client_roles, csv_path, public, fixture,
                    args.fixture.stem)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--multi-node", action="store_true", help="use the current multi-node Slurm allocation")
    parser.add_argument("--out", type=Path, required=True, help="fresh directory for this run")
    parser.add_argument("--port", type=int, required=True)
    parser.add_argument("--bin-dir", type=Path, default=Path(__file__).resolve().parent / "bin")
    parser.add_argument("--fixture", type=Path, required=True, help="shared comparison fixture")
    parser.add_argument("--fixture-partition", choices=("unbal", "min_max_in"), default="min_max_in")
    parser.add_argument("--fixture-distinct-method", choices=("byte_presence", "bitonic_sort"),
                        default="byte_presence")
    parser.add_argument("--timeout", type=int, default=os.environ.get("ARE_TIMEOUT_SECONDS", 7200),
                        help="seconds to wait for online processes (0 disables the timer)")
    args = parser.parse_args()
    args.bin_dir = args.bin_dir.resolve()
    try:
        fixture = Fixture.read(args.fixture)
        # Client input files must be visible on every worker.
        parent = args.out.resolve().parent if args.multi_node else None
        if parent:
            parent.mkdir(parents=True, exist_ok=True)
        with tempfile.TemporaryDirectory(prefix="are-fixture-", dir=parent) as directory:
            run(args, fixture, Path(directory))
    except (OSError, RuntimeError, ValueError, subprocess.CalledProcessError) as error:
        parser.exit(1, f"{error}. Run directory: {args.out}\n")


if __name__ == "__main__":
    main()
