import importlib.util
from pathlib import Path
import unittest
s=importlib.util.spec_from_file_location('collect_stage_qp',Path(__file__).parents[1]/'tools/collect_stage.py')
m=importlib.util.module_from_spec(s);s.loader.exec_module(m)
class QpMetadata(unittest.TestCase):
    def fixture(self):
        return dict(boots=1,os_rows=[{'name':name} for name in m.QP_AOS],qstat=[{'ao':name} for name in m.QP_AOS],
                pools=[{'small_min':3,'payload_min':4,'line_min':1}],console=[{'tx_drop':0}],
                irq=[{'lost':0,'frame_drop':0}])
    def test_complete(self):self.assertTrue(m.validate_qp_metadata(**self.fixture())[0])
    def test_partial_integration_cannot_pass(self):
        data=self.fixture();data['os_rows']=[{'name':'cue'},{'name':'light'},{'name':'console'}]
        self.assertFalse(m.validate_qp_metadata(**data)[0])
    def test_missing_boot_or_telemetry(self):
        for field in self.fixture():
            data=self.fixture();data[field]=0 if field=='boots' else []
            self.assertFalse(m.validate_qp_metadata(**data)[0])
    def test_losses_fail_nominal(self):
        for field,row in [('console',{'tx_drop':1}),('irq',{'lost':1}),('irq',{'frame_drop':1})]:
            data=self.fixture();data[field]=[row]
            self.assertFalse(m.validate_qp_metadata(**data)[0])
