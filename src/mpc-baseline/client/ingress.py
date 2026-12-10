"""One application datagram per client per server over private channels."""
import argparse
from contextlib import ExitStack
import json
import os
from pathlib import Path
import resource
import secrets
import select
import socket
import struct
import subprocess
import sys
import tempfile
import time

sys.path.insert(0, str(Path(__file__).resolve().parents[3] / "scripts"))
from fixtures.noise import WORD_BITS, discrete_laplace, lcb_scale

RING_MASK = (1 << WORD_BITS) - 1
CLIENT_ID = struct.Struct("!I")
TIMEOUT = 60


def socket_address(endpoint):
    endpoint = os.fspath(endpoint)
    if endpoint.startswith("udp://"):
        host, port = endpoint[6:].rsplit(":", 1)
        socket.inet_pton(socket.AF_INET, host)
        return socket.AF_INET, (host, int(port))
    return socket.AF_UNIX, endpoint


def submit(client_id, row, endpoints):
    """Split one client's row and send the two coordinate-wise additive shares."""
    if len(endpoints) != 2 or not row or any(type(value) is not int for value in row):
        raise ValueError("expected a nonempty integer row and two server addresses")
    addresses = [socket_address(e) for e in endpoints]
    family = addresses[0][0]
    if addresses[1][0] != family:
        raise ValueError("both endpoints must use the same transport")
    start = time.perf_counter_ns()
    cpu_start = time.process_time_ns()
    words = struct.Struct("!" + "Q" * len(row))
    first = secrets.token_bytes(words.size)
    second = words.pack(*((value - share) & RING_MASK
                          for value, share in zip(row, words.unpack(first))))
    header = CLIENT_ID.pack(client_id)
    packets = (header + first, header + second)
    cpu_ns = time.process_time_ns() - cpu_start
    sent = 0
    with socket.socket(family, socket.SOCK_DGRAM) as sender:
        sender.settimeout(TIMEOUT)
        for packet, (_, address) in zip(packets, addresses):
            sent += sender.sendto(packet, address)
    return dict(client_id=client_id, client_cpu_ns=cpu_ns,
                client_elapsed_ns=time.perf_counter_ns() - start,
                share_payload_bytes=len(first) + len(second), app_bytes_sent=sent,
                client_peak_rss_kib=resource.getrusage(resource.RUSAGE_SELF).ru_maxrss)


def receive(endpoint, output, clients, width):
    """Collect one server's shares and write its private MP-SPDZ input in ID order."""
    widths = [width] * clients if isinstance(width, int) else width
    if clients < 1 or len(widths) != clients or any(size < 1 for size in widths):
        raise ValueError("expected a positive input width for each client")
    wire_rows = {width: struct.Struct("!" + "q" * width) for width in set(widths)}
    size = CLIENT_ID.size + max(row.size for row in wire_rows.values())
    rows = [None] * clients
    family, address = socket_address(endpoint)
    with socket.socket(family, socket.SOCK_DGRAM) as receiver:
        receiver.bind(address)
        if family == socket.AF_INET:
            print(f"Listening on {endpoint}", file=sys.stderr, flush=True)
        try:
            receiver.settimeout(TIMEOUT)
            for _ in range(clients):
                packet = receiver.recv(size + 1)
                if len(packet) < CLIENT_ID.size:
                    raise ValueError("incorrect share datagram size")
                client_id, = CLIENT_ID.unpack_from(packet)
                if client_id >= clients or rows[client_id] is not None:
                    raise ValueError("unexpected or duplicate client ID")
                wire_row = wire_rows[widths[client_id]]
                if len(packet) != CLIENT_ID.size + wire_row.size:
                    raise ValueError("incorrect share datagram size")
                rows[client_id] = wire_row.unpack_from(packet, CLIENT_ID.size)
        finally:
            if family == socket.AF_UNIX:
                Path(endpoint).unlink()
    with Path(output).open("x", encoding="ascii") as stream:
        for row in rows:
            stream.write(" ".join(map(str, row)) + "\n")


def _serial_holders(command, endpoints, rows, sender_options):
    metrics = []
    for client_id, row in enumerate(rows):
        process = subprocess.run(command + ["submit", str(client_id), *endpoints, *sender_options],
                                 input=json.dumps(row), stdout=subprocess.PIPE,
                                 text=True, check=True, timeout=TIMEOUT)
        metrics.append(json.loads(process.stdout))
    return metrics


def _ready_holders(command, endpoints, rows, sender_options):
    # A single parent's close broadcasts EOF to every blocked holder. Only the
    # harness transfers ready/release signals, outside the MPC channels.
    with ExitStack() as stack:
        ready_read, ready_write = os.pipe()
        gate_read, gate_write = os.pipe()
        ready = stack.enter_context(os.fdopen(ready_read, "rb", buffering=0))
        signal = stack.enter_context(os.fdopen(ready_write, "wb", buffering=0))
        gate = stack.enter_context(os.fdopen(gate_read, "rb", buffering=0))
        release = stack.enter_context(os.fdopen(gate_write, "wb", buffering=0))
        holders = []
        try:
            for client_id, row in enumerate(rows):
                args = ["submit", str(client_id), *endpoints, *sender_options, "--harness-fds",
                        str(signal.fileno()), str(gate.fileno())]
                proc = subprocess.Popen(command + args, stdin=subprocess.PIPE,
                                        stdout=subprocess.PIPE, text=True,
                                        pass_fds=(signal.fileno(), gate.fileno()))
                holders.append(proc)
                proc.stdin.write(json.dumps(row))
                proc.stdin.close()
                proc.stdin = None
            signal.close()
            gate.close()
            remaining = len(holders)
            deadline = time.monotonic() + TIMEOUT
            while remaining:
                if not select.select([ready], [], [], max(0, deadline - time.monotonic()))[0]:
                    raise TimeoutError("timed out waiting for input holders")
                signals = ready.read(remaining)
                if not signals:
                    raise RuntimeError("a holder exited before the start gate")
                remaining -= len(signals)
            released_at = time.perf_counter()
            release.close()
            metrics = []
            for proc in holders:
                output, _ = proc.communicate(timeout=TIMEOUT)
                if proc.returncode:
                    raise RuntimeError("input holder failed")
                metrics.append(json.loads(output))
            return metrics, released_at
        finally:
            for proc in holders:
                if proc.poll() is None:
                    proc.kill()
                proc.wait()
                if proc.stdin is not None:
                    proc.stdin.close()
                proc.stdout.close()


def _stage(rows, run_dir, run_holders, lcb_data_bits):
    if not rows or any(not row for row in rows):
        raise ValueError("expected a nonempty row for each client")
    sender_options = []
    widths = [len(row) for row in rows]
    if lcb_data_bits is not None:
        sender_options = ["--lcb-noise", str(len(rows)), str(lcb_data_bits)]
        widths = [2 * width for width in widths]
    width_arg = str(widths[0]) if len(set(widths)) == 1 else ",".join(map(str, widths))
    root = Path(run_dir).resolve()
    root.mkdir(mode=0o700, parents=True, exist_ok=True)
    # Linux filesystem Unix-socket addresses have a 108-byte pathname limit.
    with tempfile.TemporaryDirectory(prefix="mpc-ingress-", dir="/tmp") as sockets:
        endpoints = [str(Path(sockets) / str(party)) for party in range(2)]
        receivers = []
        command = [sys.executable, str(Path(__file__).resolve())]
        try:
            for party, endpoint in enumerate(endpoints):
                directory = root / f"party-{party}"
                directory.mkdir(mode=0o700)
                output = directory / f"Input-P{party}-0"
                receivers.append(subprocess.Popen(command + [
                    "receive", endpoint, str(output), str(len(rows)), width_arg
                ]))
            deadline = time.monotonic() + TIMEOUT
            while not all(Path(addr).is_socket() for addr in endpoints):
                if any(proc.poll() is not None for proc in receivers):
                    raise RuntimeError("an input receiver exited before binding")
                if time.monotonic() >= deadline:
                    raise TimeoutError("timed out waiting for input receivers")
                time.sleep(0.005)
            result = run_holders(command, endpoints, rows, sender_options)
            for proc in receivers:
                if proc.wait(timeout=TIMEOUT) != 0:
                    raise RuntimeError("input receiver failed")
        finally:
            for proc in receivers:
                if proc.poll() is None:
                    proc.kill()
                proc.wait()
    return result


def stage_inputs(rows, run_dir, *, lcb_data_bits=None):
    """Return per-client records after serially launching each isolated holder."""
    return _stage(rows, run_dir, _serial_holders, lcb_data_bits)


def stage_ready_inputs(rows, run_dir, *, lcb_data_bits=None):
    """Return (per-client records, time.perf_counter() at concurrent release).

    All processes exit before return. Each VM reads its own staged input at
    run_dir/party-{party}/Input-P{party}-0. Use fresh party directories.
    """
    return _stage(rows, run_dir, _ready_holders, lcb_data_bits)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    actions = parser.add_subparsers(required=True, dest="action")
    sender = actions.add_parser("submit", help="read one client's integer row as JSON on stdin")
    sender.add_argument("client_id", type=int)
    sender.add_argument("endpoints", nargs=2)
    sender.add_argument("--lcb-noise", type=int, nargs=2, metavar=("ROUNDS", "DATA_BITS"),
                        help="sample this round's discrete Fenwick noise privately before sharing")
    sender.add_argument("--harness-fds", type=int, nargs=2, help=argparse.SUPPRESS)
    collector = actions.add_parser("receive", help="stage one server's MP-SPDZ input file")
    collector.add_argument("endpoint")
    collector.add_argument("output")
    collector.add_argument("clients", type=int)
    collector.add_argument("width", help="one row width, or comma-separated widths in client-ID order")
    args = parser.parse_args()
    os.umask(0o077)
    if args.action == "submit":
        row = json.load(sys.stdin)
        if args.lcb_noise:
            rounds, data_bits = args.lcb_noise
            scale = lcb_scale(rounds, len(row), data_bits)
            if not 0 <= args.client_id < rounds or any(type(x) is not int or not 0 <= x < 1 << data_bits for x in row):
                raise ValueError("invalid LCB client or unsigned data")
            rng = secrets.SystemRandom()
            row += [discrete_laplace(rng, scale) for _ in range(len(row))]
        if args.harness_fds:
            signal_fd, gate_fd = args.harness_fds
            os.write(signal_fd, b"R")
            os.close(signal_fd)
            os.read(gate_fd, 1)
            os.close(gate_fd)
        print(json.dumps(submit(args.client_id, row, args.endpoints)))
    else:
        widths = [int(width) for width in args.width.split(",")]
        receive(args.endpoint, args.output, args.clients, widths[0] if len(widths) == 1 else widths)


if __name__ == "__main__":
    main()
