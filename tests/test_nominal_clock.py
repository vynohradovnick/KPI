import sys
from pathlib import Path
import unittest
sys.path.insert(0, str(Path(__file__).resolve().parents[1]/"tools"))
from validate_nominal_clock import calibrate


class NominalClock(unittest.TestCase):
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
