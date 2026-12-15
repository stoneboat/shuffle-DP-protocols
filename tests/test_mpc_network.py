"""Check the inter-server latency model without timing the test machine."""
from pathlib import Path
import sys
import unittest
from unittest.mock import Mock, patch

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "src/mpc-baseline/scripts"))
import network
import peer_meter


class NetworkTest(unittest.TestCase):
    def test_direct_path_uses_no_proxy(self):
        with patch.object(network, "echo_rtt_ms") as probe:
            direct = network.calibrate(None, "local")
            with direct.connect(None, None) as meter:
                self.assertIsNone(meter)
            probe.assert_not_called()

    def test_calibration(self):
        for name, target in [("lan", 0.1), ("wan", 100)]:
            with patch.object(network, "echo_rtt_ms", side_effect=[0.04, target]):
                profile = network.calibrate(None, name)
                self.assertAlmostEqual(profile.delay_s, (target - 0.04) / 2000)
                self.assertEqual(profile.columns()["echo_rtt_ms"], target)

    def test_no_negative_delay(self):
        with patch.object(network, "echo_rtt_ms", return_value=0.25):
            for name in ("control", "lan"):
                profile = network.calibrate(None, name)
                self.assertEqual(profile.delay_s, 0)
                self.assertEqual(profile.echo_ms, 0.25)

    def test_pipelined_bytes_and_half_close(self):
        source = Mock()
        source.recv.side_effect = [b"one", b"two", b""]
        now = [0.0]
        def advance(seconds):
            now[0] += seconds

        with patch.object(peer_meter, "time") as clock, patch.object(peer_meter, "select") as poll:
            clock.perf_counter.side_effect = lambda: now[0]
            clock.sleep.side_effect = advance
            poll.select.return_value = ([source], [], [])
            self.assertEqual(list(peer_meter._delayed_chunks(source, 0.05)), [b"one", b"two"])
            self.assertEqual(now[0], 0.05)


if __name__ == "__main__":
    unittest.main()
