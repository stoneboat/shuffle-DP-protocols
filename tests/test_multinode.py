"""Slurm request and placement checks. No scheduler or network needed."""
import os
from pathlib import Path
import sys
import unittest
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "src/are-protocol-network"))
import multinode
from submit_multinode import CASES, SIZES, request


class MultiNodeTest(unittest.TestCase):
    def test_layout(self):
        self.assertEqual([multinode.nodes_needed(n, 24) for n in SIZES], [3, 3, 4, 5, 8, 13, 24, 45])
        self.assertEqual(multinode.nodes_needed(1024, 32), 34)
        env = dict(SLURM_JOB_NODELIST="node[1-4]", SLURMD_NODENAME="node3",
                   SLURM_CPUS_PER_TASK="24", SLURM_JOB_PARTITION="cpu-small")
        with patch.dict(os.environ, env), patch("multinode.subprocess.check_output",
                                                return_value="node1\nnode2\nnode3\nnode4\n"):
            evaluator, relay, workers, cpus = multinode.allocation(32)
            self.assertEqual((evaluator, relay, workers, cpus), ("node3", "node1", ["node2", "node4"], 24))
            self.assertIn("--nodelist=node2,node4", multinode.step(workers, cpus))
            with self.assertRaises(ValueError):
                multinode.allocation(64)

    def test_grid(self):
        ports = set()
        for n in SIZES:
            for case in CASES:
                cmd = request(case, n, 24, None, "01:00:00", "gts-vzikas3")
                large = case in ("lcb", "bitonic_sort") and n >= 512
                self.assertIn("--partition=cpu-medium" if large else "--partition=cpu-small", cmd)
                self.assertIn("--mem=360G" if large else "--mem=128G", cmd)
                self.assertIn(f"--nodes={multinode.nodes_needed(n, 24)}", cmd)
                self.assertIn(f"--ntasks={multinode.nodes_needed(n, 24)}", cmd)
                self.assertIn("--ntasks-per-node=1", cmd)
                first = int(cmd[cmd.index("exp.slurm") + 2])
                used = set(range(first, first + 2 * n + 1))
                self.assertFalse(ports.intersection(used))
                self.assertLess(max(used), 32768)
                ports.update(used)
        self.assertIn("--partition=cpu-medium", request("gausssum", 8, 24, "cpu-medium",
                                                        "01:00:00", "gts-vzikas3"))

    def test_submission_is_opt_in(self):
        import submit_multinode
        with patch.object(sys, "argv", ["submit_multinode.py"]), patch("os.chdir"), \
                patch("subprocess.run") as run, patch("builtins.print") as log:
            self.assertEqual(submit_multinode.main(), 0)
            self.assertIn("--nodes=3", log.call_args.args[0])
            self.assertEqual(log.call_count, 4)
            self.assertIn("byte_presence", str(log.call_args_list))
            self.assertNotIn("bitonic_sort", str(log.call_args_list))
            run.assert_not_called()


if __name__ == "__main__":
    unittest.main()
