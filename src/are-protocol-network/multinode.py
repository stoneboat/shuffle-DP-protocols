"""Slurm placement for ARE. Run this file as a worker only on client nodes."""
import json
import os
from pathlib import Path
import shutil
import socket
import subprocess
import sys
import tempfile
import time


def nodes_needed(clients, cpus):
    return 2 + (clients + cpus - 1) // cpus


def allocation(clients):
    partition = os.environ.get("SLURM_JOB_PARTITION")
    if partition not in ("cpu-small", "cpu-medium"):
        raise ValueError("Multi-node ARE requires a cpu-small or cpu-medium allocation")
    cpus = int(os.environ["SLURM_CPUS_PER_TASK"])
    hosts = subprocess.check_output(
        ["scontrol", "show", "hostnames", os.environ["SLURM_JOB_NODELIST"]], text=True
    ).split()
    expected = nodes_needed(clients, cpus)
    if len(hosts) != expected or len(set(hosts)) != expected:
        raise ValueError(f"Expected {expected} distinct nodes for {clients} clients and {cpus} CPUs per node")
    # The controller and evaluator must use the same machine's monotonic clock.
    controller = os.environ.get("SLURMD_NODENAME") or socket.gethostname().split(".")[0]
    hosts.remove(controller)
    relay, *workers = hosts
    return controller, relay, workers, cpus


def step(hosts, cpus):
    return ["srun", "--exact", "--kill-on-bad-exit=1", "--cpu-bind=cores",
            f"--nodes={len(hosts)}", f"--ntasks={len(hosts)}", "--ntasks-per-node=1",
            f"--cpus-per-task={cpus}", "--nodelist=" + ",".join(hosts)]


def release(sync):
    gate = sync / "start.tmp"
    gate.write_text(str(time.clock_gettime_ns(time.CLOCK_MONOTONIC)) + "\n")
    gate.rename(sync / "start")


def stop(children):
    for child in children.values():
        if child.poll() is None:
            child.terminate()
    for child in children.values():
        try:
            child.wait(timeout=5)
        except subprocess.TimeoutExpired:
            child.kill()
            child.wait()


def run(roles, client_roles, out, sync, env, encryption, placement, deadline, wait_until):
    evaluator, relay, workers, cpus = placement
    evaluator_ip, relay_ip = map(socket.gethostbyname, (evaluator, relay))
    # Server compute budgets stay fixed even on nodes with more client slots.
    server_threads = min(cpus, 24)
    env = dict(env, OMP_NUM_THREADS=str(server_threads))
    plan = {"evaluator": evaluator, "relay": relay, "workers": workers,
            "cpus": cpus, "clients": len(client_roles), "encryption": encryption,
            "evaluator_ip": evaluator_ip, "relay_ip": relay_ip}
    (out / "placement.json").write_text(json.dumps(plan, indent=2) + "\n")
    with (out / "clients.json").open("x") as file:
        json.dump([roles[name] for name in client_roles], file, default=str)
    commands = {
        "relay": step([relay], cpus) + roles["relay"],
        "analyzer": step([evaluator], cpus) + roles["analyzer"] + ["--relay-host", relay_ip],
        "workers": step(workers, cpus) + ["--input=all", sys.executable, Path(__file__).resolve(), out],
    }
    key = os.urandom(32) if encryption == "common-key" else None
    if key:
        commands["analyzer"].extend(["--session-key-file", "-"])
    children = {}
    try:
        for role, command in commands.items():
            with (out / f"{role}.log").open("x") as log:
                children[role] = subprocess.Popen(
                    command, env=env, stdout=log, stderr=subprocess.STDOUT,
                    stdin=subprocess.DEVNULL if role == "relay" else subprocess.PIPE)
        # Separate srun steps keep both the key and the start signal off the relay.
        with children["analyzer"].stdin as pipe:
            if key:
                pipe.write(key)
        with children["workers"].stdin as pipe:
            pipe.write((key.hex() if key else "-").encode() + b"\n")
            pipe.flush()
            del key
            ready = [sync / "evaluator.ready"] + [sync / f"node-{i}.ready" for i in range(len(workers))]
            wait_until(lambda: all(p.is_file() for p in ready), children, deadline)
            release(sync)
            pipe.write(b"GO\n")
        wait_until(lambda: all(p.poll() is not None for p in children.values()), children, deadline)
        for name, process in children.items():
            if process.returncode:
                raise RuntimeError(f"{name} failed with status {process.returncode}")
    finally:
        stop(children)
    return {"deployment": "multinode", "slurm_partition": os.environ["SLURM_JOB_PARTITION"],
            "client_nodes": len(workers), "cpus_per_node": cpus, "client_start": "node_local_release"}


def worker(out):
    from run_experiment import wait_until

    plan = json.loads((out / "placement.json").read_text())
    host = os.environ["SLURMD_NODENAME"]
    rank = plan["workers"].index(host)
    cpus = plan["cpus"]
    start = rank * cpus
    commands = json.loads((out / "clients.json").read_text())[start:start + cpus]
    cores = sorted(os.sched_getaffinity(0))
    if len(cores) < len(commands):
        raise RuntimeError(f"{host} has only {len(cores)} allocated CPUs for {len(commands)} clients")
    header = sys.stdin.buffer.readline()
    key = bytes.fromhex(header.decode()) if plan["encryption"] == "common-key" else None
    if (key is None and header != b"-\n") or (key is not None and len(key) != 32):
        raise ValueError("Invalid worker initialization")
    children = {}
    with tempfile.TemporaryDirectory(prefix="are-sync-", dir="/tmp") as directory:
        local = Path(directory)
        env = dict(os.environ, ARE_BENCHMARK_SYNC=directory, OMP_NUM_THREADS="1")
        try:
            for offset, command in enumerate(commands):
                role = f"client-{start + offset}"
                command.extend(["--host", plan["evaluator_ip"], "--relay-host", plan["relay_ip"]])
                if key:
                    command.extend(["--session-key-file", "-"])
                with (out / f"{role}.log").open("x") as log:
                    children[role] = subprocess.Popen(
                        ["taskset", "-c", str(cores[offset]), *command], env=env,
                        stdout=log, stderr=subprocess.STDOUT,
                        stdin=subprocess.PIPE if key else subprocess.DEVNULL)
                if key:
                    with children[role].stdin as pipe:
                        pipe.write(key)
            del key
            wait_until(lambda: all((local / f"{role}.ready").is_file() for role in children), children, None)
            (out / "sync" / f"node-{rank}.ready").touch()
            if sys.stdin.buffer.readline() != b"GO\n":
                raise RuntimeError("Missing benchmark release")
            release(local)
            wait_until(lambda: all(p.poll() is not None for p in children.values()), children, None)
            for role, process in children.items():
                if process.returncode:
                    raise RuntimeError(f"{role} failed with status {process.returncode}")
                shutil.copyfile(local / f"{role}.csv", out / "sync" / f"{role}.csv")
        finally:
            stop(children)


if __name__ == "__main__":
    worker(Path(sys.argv[1]))
