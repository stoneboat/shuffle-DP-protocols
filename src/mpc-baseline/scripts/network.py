"""Latency profiles for the link between the two Semi2k VMs."""

from contextlib import nullcontext
from dataclasses import dataclass
import socket
from statistics import median
import time

from peer_meter import PeerMeter


# Round trips, in milliseconds. See the network experiments in the README.
RTT_MS = {"local": None, "control": 0.0, "lan": 0.1, "wan": 100.0}


@dataclass(frozen=True)
class Network:
    name: str = "local"
    delay_s: float = 0.0
    echo_ms: float = None

    def connect(self, run, hosts):
        if self.name == "local":
            return nullcontext()
        ports = [int(line.rsplit(":", 1)[1]) for line in hosts.read_text().splitlines()]
        return PeerMeter(run, ports, self.delay_s)

    def columns(self):
        return dict(network=self.name, target_rtt_ms=RTT_MS[self.name],
                    proxy_delay_one_way_ms=1000 * self.delay_s, echo_rtt_ms=self.echo_ms)


def echo_rtt_ms(workspace, delay_s, samples=11):
    """Measure a one-byte round trip over a fresh proxy outside the trial."""
    with socket.socket() as listener, socket.socket() as other:
        for sock in (listener, other):
            sock.bind(("127.0.0.1", 0))
        listener.listen()
        listener.settimeout(5)
        ports = [sock.getsockname()[1] for sock in (listener, other)]
        with PeerMeter(workspace, ports, delay_s) as meter:
            port = int(meter.hostfiles[1].read_text().splitlines()[0].split(":")[1])
            with socket.create_connection(("127.0.0.1", port), timeout=5) as a, listener.accept()[0] as b:
                for sock in (a, b):
                    sock.settimeout(5)
                    sock.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
                times = []
                for _ in range(samples + 1):
                    start = time.perf_counter()
                    a.sendall(b"x")
                    b.sendall(b.recv(1))
                    if a.recv(1) != b"x":
                        raise RuntimeError("peer latency probe failed")
                    times.append((time.perf_counter() - start) * 1000)
    return median(times[1:])


def calibrate(workspace, name):
    target = RTT_MS[name]
    if target is None:
        return Network()
    # Subtract the local TCP and forwarding overhead from the desired RTT.
    baseline = echo_rtt_ms(workspace, 0)
    delay = max(0, target - baseline) / 2000
    observed = echo_rtt_ms(workspace, delay) if delay else baseline
    if target and delay and abs(observed - target) > 0.05 * target:
        delay = max(0, delay + (target - observed) / 2000)
        observed = echo_rtt_ms(workspace, delay)
    return Network(name, delay, observed)
