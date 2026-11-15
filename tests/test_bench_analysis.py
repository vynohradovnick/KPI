import sys
from pathlib import Path
import unittest
sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))
from analyze_bench import validate


class BenchValidation(unittest.TestCase):
    def trials(self, numbers=range(30), unit="ms"):
        return "\n".join(f"BENCH trial={n} latency=80 unit={unit}" for n in numbers) + "\nBENCH done"

    def test_missing_trial_is_failure(self):
        self.assertEqual(validate(self.trials(range(29)), "mutex")["status"], "failed")

    def test_duplicate_trial_is_failure(self):
        self.assertEqual(validate(self.trials([0] * 30), "binary")["status"], "failed")

    def test_wrong_unit_is_failure(self):
        self.assertEqual(validate(self.trials(), "isr")["status"], "failed")

    def test_queue_loss_must_be_accounted(self):
        text = "BENCH queue sent=100 kept=4 dropped=95 timeout=1 wait_ms=20\nBENCH done"
        self.assertEqual(validate(text, "queue")["status"], "failed")

    def test_unrelated_fatal_does_not_establish_malloc_hook(self):
        self.assertEqual(validate("FATAL assert", "heap")["status"], "failed")

    def test_checked_stack_must_reach_hook(self):
        text = "BENCH stack words=80 check=2\nFATAL assert"
        self.assertEqual(validate(text, "stack-on")["status"], "failed")

    def test_valid_trials_preserve_measured_distribution(self):
        result = validate(self.trials(), "mutex")
        self.assertEqual(result["status"], "verified")
        self.assertEqual(result["observations"]["latency_ms"]["n"], 30)


if __name__ == "__main__":
    unittest.main()
