"""Measure inter-party TCP streams and optionally delay each direction."""

from collections import deque
import contextlib
import select
import socket
import socketserver
import threading
import time
from pathlib import Path


def _delayed_chunks(source, delay):
    # Read ahead while earlier bytes are in flight. Sleeping once per recv()
    # would turn the delay into a throughput limit on large transfers.
    pending = deque()
    while True:
        if pending:
            due, chunk = pending[0]
            remaining = due - time.perf_counter()
            if remaining <= 0:
                pending.popleft()
                if not chunk:
                    return
                yield chunk
                continue
            # A scheduler sleep can exceed the entire 50 us LAN delay.
            if remaining < 0.00008:
                continue
            if len(pending) >= 256 or not pending[-1][1]:
                time.sleep(remaining)
                continue
            if not select.select([source], [], [], remaining)[0]:
                continue
        chunk = source.recv(65536)
        pending.append((time.perf_counter() + delay, chunk))


class _Relay(socketserver.BaseRequestHandler):
    def handle(self):
        meter = self.server.meter
        destination = self.server.party
        try:
            # A VM may contact the proxy before its peer has started listening.
            deadline = time.monotonic() + 15
            while True:
                try:
                    remote = socket.create_connection(("127.0.0.1", meter.ports[destination]))
                    break
                except ConnectionRefusedError:
                    if time.monotonic() >= deadline:
                        raise
                    time.sleep(0.01)
            with remote:
                # Simultaneous forwarding lets full-duplex TLS exchanges drain.
                local = self.request
                for sock in (local, remote):
                    sock.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)

                def copy(source, target, sender):
                    count = 0
                    try:
                        for chunk in _delayed_chunks(source, meter.delay_s):
                            target.sendall(chunk)
                            count += len(chunk)
                    except OSError as exc:
                        meter.record_error(exc)
                    finally:
                        with contextlib.suppress(OSError):
                            target.shutdown(socket.SHUT_WR)
                        with meter.lock:
                            meter.sent_bytes[sender] += count

                incoming = threading.Thread(target=copy, args=(remote, local, destination))
                incoming.start()
                copy(local, remote, 1 - destination)
                incoming.join()
        except OSError as exc:
            meter.record_error(exc)


class PeerMeter:
    """Use hostfiles[party] with -ip, then read sent_bytes[party] after exit.

    The caller supplies the two actual, distinct VM listening ports and an
    existing trial directory. Start both VMs inside the context and wait for
    both to exit before leaving it. Self-connections use the real ports.
    """

    def __init__(self, run_dir, ports, delay_s=0.0):
        if len(ports) != 2 or ports[0] == ports[1]:
            raise ValueError("expected two distinct VM ports")
        self.ports = tuple(ports)
        self.delay_s = delay_s
        self.hostfiles = [Path(run_dir) / f"meter-hosts-{i}" for i in range(2)]
        self.sent_bytes = [0, 0]
        self.lock = threading.Lock()
        self.errors = []
        self.stack = contextlib.ExitStack()

    def record_error(self, exc):
        with self.lock:
            self.errors.append(exc)

    def __enter__(self):
        proxy_ports = []
        try:
            for party in range(2):
                service = self.stack.enter_context(socketserver.ThreadingTCPServer(
                    ("127.0.0.1", 0), _Relay))
                service.party = party
                service.meter = self
                # The OS can assign an ephemeral port chosen for a not-yet-started VM.
                if service.server_address[1] in self.ports:
                    raise OSError("proxy port collided with a VM port; retry the trial")
                thread = threading.Thread(target=service.serve_forever, args=(0.02,))
                thread.start()
                self.stack.callback(thread.join)
                self.stack.callback(service.shutdown)
                proxy_ports.append(service.server_address[1])
            for party, file in enumerate(self.hostfiles):
                addresses = [self.ports[i] if party == i else proxy_ports[i] for i in range(2)]
                file.write_text("".join(f"127.0.0.1:{port}\n" for port in addresses))
            return self
        except BaseException:
            self.stack.close()
            raise

    def __exit__(self, typ, value, traceback):
        self.stack.close()  # ThreadingTCPServer joins all stream handlers here.
        if typ is None and self.errors:
            raise RuntimeError("inter-party TCP byte measurement failed") from self.errors[0]
