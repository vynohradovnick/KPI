import sys
from pathlib import Path
import unittest
sys.path.insert(0, str(Path(__file__).resolve().parents[1]/"tools"))
from validate_nominal_clock import calibrate, nominal_led_edges


class NominalClock(unittest.TestCase):
    def test_boot_led_is_not_a_SHOW_event(self):
        selected, missing, censored = nominal_led_edges(
            [(0, 0), (20_000_000_000, 1), (40_000_000_000, 0), (60_000_000_000, 1)],
            [(0, 0), (991275, 1), (8998100, 0), (20_032_137_725, 1),
             (35_031_820_975, 0), (60_023_645_275, 1)], 65_000_000_000)
        self.assertEqual(selected, [20032.137725, 60023.645275])
        self.assertEqual(missing, [])
        self.assertEqual(censored, [])

    def test_missing_reaction_is_not_silently_dropped(self):
        selected, missing, _ = nominal_led_edges(
            [(20_000_000_000, 1)], [(0, 0), (991275, 1), (8998100, 0)], 25_000_000_000)
        self.assertEqual(selected, [])
        self.assertEqual(missing, [20_000_000_000])

    def test_incomplete_tail_is_explicitly_censored(self):
        selected, missing, censored = nominal_led_edges(
            [(20_000_000_000, 1)], [(0, 0)], 20_100_000_000)
        self.assertEqual((selected, missing), ([], []))
        self.assertEqual(censored, [20_000_000_000])

    def test_fast_HAL_cannot_establish_native_hour(self):
        mcu = list(range(20000, 3600001, 40000))
        result = calibrate(mcu, [x/2 for x in mcu], 1803000, 31, 3605031)
        self.assertEqual(result["state"], "failed")
        self.assertAlmostEqual(result["native_per_MCU_scale"], .5)

    def test_truncated_native_capture_is_rejected(self):
        mcu = list(range(20000, 3600001, 40000))
        self.assertEqual(calibrate(mcu, mcu, 3500000, 31, 3605031)["state"], "failed")

    def test_small_quantization_has_conservative_margin(self):
        mcu = list(range(20000, 3600001, 40000))
        result = calibrate(mcu, [x+.25*(n%3) for n, x in enumerate(mcu)], 3606000, 31, 3605031)
        self.assertEqual(result["state"], "verified")
        self.assertLess(result["conservative_native_duration_ms"], 3605001)


if __name__ == "__main__":
    unittest.main()
