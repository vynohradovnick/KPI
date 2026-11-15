"""Host-only readback validation for the idle-board reset check."""
import sys
from pathlib import Path
import unittest
sys.path.insert(0,str(Path(__file__).resolve().parents[1]/"tools"))
from check_reset import validate_snapshots

class ResetSnapshots(unittest.TestCase):
    def setUp(self):self.before={"last":2,"records":[(1,100,1),(2,200,2)]}
    def test_same_records(self):self.assertTrue(validate_snapshots(self.before,self.before))
    def test_new_uptime_after_reset(self):self.assertTrue(validate_snapshots(self.before,{"last":3,"records":[(1,100,1),(2,200,2),(3,10,1)]}))
    def test_missing_old_record(self):self.assertFalse(validate_snapshots(self.before,{"last":2,"records":[(2,200,2)]}))
    def test_repeated_record(self):self.assertFalse(validate_snapshots(self.before,{"last":2,"records":[(1,100,1),(1,100,1)]}))
    def test_changed_value(self):self.assertFalse(validate_snapshots(self.before,{"last":2,"records":[(1,101,1),(2,200,2)]}))
    def test_empty_old_snapshot(self):self.assertFalse(validate_snapshots({"last":0,"records":[]},{"last":0,"records":[]}))

if __name__=="__main__":unittest.main()
