import math
import sys
import tempfile
import unittest
from pathlib import Path
from unittest.mock import Mock

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "scripts"))
from fixtures.comparison import Fixture, expected_release
from fixtures.noise import discrete_laplace, lcb_scale, lcb_word_bits, signed_word


class LcbNoiseTest(unittest.TestCase):
    def test_sampler_rejects_negative_zero_and_keeps_tail(self):
        # First propose -0. Then accept an offset of 370 and one more block of 500.
        rng = Mock()
        rng.randrange.side_effect = (0, 0, 0, 1, 1, 370, 400, 0, 0, 1, 0, 1, 1)
        self.assertEqual(discrete_laplace(rng, 500), -870)

    def test_sensitivity_counts_every_affected_node(self):
        for rounds in range(1, 34):
            affected = [sum(i - (i & -i) < t <= i for i in range(1, rounds + 1))
                        for t in range(1, rounds + 1)]
            self.assertEqual(lcb_scale(rounds, 6, 8), max(affected) * 6 * 255)
        self.assertEqual(lcb_word_bits(1024, 6, 8), 22)

    def test_width_covers_the_prefix_wrap_bound(self):
        for rounds in (2, 3, 31, 32, 1024, 1025):
            for coordinates in (2, 6, 20):
                for data_bits in (1, 8, 30):
                    scale = lcb_scale(rounds, coordinates, data_bits)
                    bits = lcb_word_bits(rounds, coordinates, data_bits)
                    margin = (1 << (bits - 1)) - rounds * ((1 << data_bits) - 1)
                    log_prob = (math.log(2 * rounds * coordinates)
                                + rounds.bit_length() * math.log(4 / 3) - margin / (2 * scale))
                    self.assertLess(log_prob, -40 * math.log(2))

    def test_saved_fixture_keeps_its_release_width(self):
        # The first value fits the old 18-bit release but would wrap at 17 bits.
        saved = "lcb-discrete-v2\nlcb 2 1 0 8 70000 0 0 0\n70000 0 0 0\n0 0\n0 0\n"
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / "old.txt"
            path.write_text(saved)
            fixture = Fixture.read(path)
            self.assertEqual(fixture.lcb_bits, 18)
            self.assertEqual(fixture.expected[0], 70000)
            owners = fixture.write_are_inputs(path.parent)
            self.assertEqual(len(owners.read_text().split()), 4 * (8 + 18))
            new_path = path.parent / "new.txt"
            fixture.write(new_path)
            self.assertEqual(Fixture.read(new_path), fixture)

    def test_fixture_wires_and_signed_wrap(self):
        rows = [[255, 0], [255, 0], [0, 0]]
        width = lcb_word_bits(3, 2, 8)
        largest = (1 << (width - 1)) - 1
        noise = [-150, 140, largest, -largest, 300, -300]
        expected = [105, 140, signed_word(510 + largest, width), -largest,
                    signed_word(810 + largest, width), signed_word(-largest - 300, width)]
        self.assertEqual(expected_release("lcb", rows, noise), expected)
        with tempfile.TemporaryDirectory() as directory:
            folder = Path(directory)
            path = folder / "fixture"
            Fixture("lcb", 1, 0, rows, noise, expected).write(path)
            fixture = Fixture.read(path)
            owners = fixture.write_are_inputs(folder).read_text().split()
            for t, row in enumerate(rows):
                bits = (folder / f"client-{t}.txt").read_text().strip()
                self.assertEqual(owners.count(str(t)), 2 * (8 + width))
                for j, value in enumerate(noise[t * 2:t * 2 + 2]):
                    begin = 16 + j * width
                    self.assertEqual(signed_word(int(bits[begin:begin + width][::-1], 2), width), value)


if __name__ == "__main__":
    unittest.main()
