import tempfile
import unittest
from pathlib import Path
from unittest.mock import Mock

from comparison_fixtures import Fixture, expected_release
from discrete_noise import discrete_laplace, lcb_scale, lcb_word_bits, signed_word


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
        self.assertEqual(lcb_word_bits(1024, 6, 8), 23)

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
