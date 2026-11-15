"""Exercise flash detection and capture errors with authored probe samples."""
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest


SCRIPT = Path(__file__).resolve().parents[1] / "scripts" / "probe.py"


class ProbeTests(unittest.TestCase):
    def run_probe(self, rows):
        with tempfile.TemporaryDirectory(prefix="longshot-probe-") as folder:
            trace = Path(folder) / "probe_1.txt"
            trace.write_text("".join(rows), encoding="utf-8")
            return subprocess.run([sys.executable, "-I", "-B", str(SCRIPT), str(trace)],
                                  capture_output=True, text=True)

    def test_nan_is_not_a_brightness_jump(self):
        rows = []
        for frame in range(3):
            # R16_SFLOAT: 0x3c00 is 1.0 and 0x7e00 is NaN.
            nan_sample = 0x7E00 if frame == 1 else 0x3C00
            rows.append(f"{frame} 0 D abcd nan_only 1x1 76 {nan_sample:08x} 0 0 0\n")
            # R16G16_SFLOAT: a NaN in R must not hide a real jump in G.
            jump_sample = 0x4C007E00 if frame == 1 else 0x3C003C00
            rows.append(f"{frame} 1 D abcd real_jump 1x1 83 {jump_sample:08x} 0 0 0\n")
            rows.append("\n")
        result = self.run_probe(rows)
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertNotIn("nan_only", result.stdout)
        self.assertIn("real_jump", result.stdout)
        self.assertIn("['nan', '16']", result.stdout)
        self.assertIn("\n1 entries far from both neighbours\n", result.stdout)

    def test_packed_red_nan_does_not_hide_green_jump(self):
        rows = []
        for frame in range(3):
            # B10G11R11: (1, 1, 1), (NaN, 1, 1), (NaN, 16, 1).
            nan_sample = 0x781E07C1 if frame == 1 else 0x781E03C0
            jump_sample = 0x782607C1 if frame == 1 else 0x781E03C0
            rows.append(f"{frame} 0 D abcd packed_nan_only 1x1 122 {nan_sample:08x} 0 0 0\n")
            rows.append(f"{frame} 1 D abcd packed_real_jump 1x1 122 {jump_sample:08x} 0 0 0\n")
        result = self.run_probe(rows)
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertNotIn("packed_nan_only", result.stdout)
        self.assertIn("packed_real_jump", result.stdout)
        self.assertIn("['nan', '16', '1']", result.stdout)
        self.assertIn("\n1 entries far from both neighbours\n", result.stdout)

    def assert_packed_nan_channel(self, channel, mbits):
        shifts = (0, 11, 22)
        masks = (2047, 2047, 1023)
        other = (channel + 1) % 3
        for mantissa in range(1, 1 << mbits):
            with self.subTest(channel=channel, mantissa=mantissa):
                nan_word = (0x781E03C0 & ~(masks[channel] << shifts[channel]))
                nan_word |= ((31 << mbits) | mantissa) << shifts[channel]
                jump_word = nan_word & ~(masks[other] << shifts[other])
                jump_word |= (19 << (5 if other == 2 else 6)) << shifts[other]
                rows = []
                for frame in range(3):
                    a = nan_word if frame == 1 else 0x781E03C0
                    b = jump_word if frame == 1 else 0x781E03C0
                    rows.append(f"{frame} 0 D abcd nan_only 1x1 122 {a:08x} 0 0 0\n")
                    rows.append(f"{frame} 1 D abcd real_jump 1x1 122 {b:08x} 0 0 0\n")
                result = self.run_probe(rows)
                self.assertEqual(result.returncode, 0, result.stderr)
                self.assertNotIn("nan_only", result.stdout)
                self.assertIn("real_jump", result.stdout)
                expected = ['1', '1', '1']
                expected[channel], expected[other] = 'nan', '16'
                self.assertIn(str(expected), result.stdout)
                self.assertIn("\n1 entries far from both neighbours\n", result.stdout)

    def test_packed_red_nan_payloads(self):
        self.assert_packed_nan_channel(0, 6)

    def test_packed_green_nan_payloads(self):
        self.assert_packed_nan_channel(1, 6)

    def test_packed_blue_nan_payloads(self):
        self.assert_packed_nan_channel(2, 5)

    def test_packed_finite_and_infinity_controls(self):
        for channel, (shift, mbits) in enumerate(((0, 6), (11, 6), (22, 5))):
            mask = ((1 << (mbits + 5)) - 1) << shift
            cases = ((0, '0'), (1, '%.4g' % (2.0 ** (-14 - mbits))),
                     ((1 << mbits) - 1, '%.4g' % ((1 - 2.0 ** -mbits) * 2.0 ** -14)),
                     (20 << mbits, '32'), (31 << mbits, '1e+30'))
            for bits, decoded in cases:
                with self.subTest(channel=channel, bits=bits):
                    # A separate finite jump exposes even zero/subnormal output.
                    other = (channel + 1) % 3
                    other_shift, other_mbits = ((0, 6), (11, 6), (22, 5))[other]
                    word = (0x781E03C0 & ~mask) | (bits << shift)
                    word &= ~(((1 << (other_mbits + 5)) - 1) << other_shift)
                    word |= (19 << other_mbits) << other_shift
                    rows = [f"{frame} 0 D abcd control 1x1 122 "
                            f"{(word if frame == 1 else 0x781E03C0):08x} 0 0 0\n"
                            for frame in range(3)]
                    result = self.run_probe(rows)
                    self.assertEqual(result.returncode, 0, result.stderr)
                    expected = ['1', '1', '1']
                    expected[channel], expected[other] = decoded, '16'
                    self.assertIn(str(expected), result.stdout)
                    self.assertIn("\n1 entries far from both neighbours\n", result.stdout)

    def test_reports_incorrect_frame_count(self):
        for count in (0, 1, 2, 4):
            with self.subTest(count=count):
                rows = [f"{frame} 0 D abcd target 1x1 76 00003c00 0 0 0\n" for frame in range(count)]
                result = self.run_probe(rows)
                self.assertEqual(result.returncode, 1)
                self.assertIn(f"expected 3 frames, found {count}", result.stderr)
                self.assertIn("Capture a new probe_", result.stderr)
                self.assertNotIn("Traceback", result.stderr)

    def test_reports_truncated_row_with_line_number(self):
        rows = ["0 0 D abcd target 1x1 76 00003c00 0 0 0\n", "\n", "1 0 D abcd target 1x1 76 00003c00\n",
                "2 0 D abcd target 1x1 76 00003c00 0 0 0\n"]
        result = self.run_probe(rows)
        self.assertEqual(result.returncode, 1)
        self.assertIn("line 3 is incomplete", result.stderr)
        self.assertNotIn("Traceback", result.stderr)


if __name__ == "__main__":
    unittest.main()
