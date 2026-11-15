"""Synthetic host protocol fixtures; these are not MCU experiment evidence."""
import importlib.util
import json
from pathlib import Path
import sys
import tempfile
import unittest
from unittest.mock import patch

tools = Path(__file__).resolve().parents[1] / "tools"
sys.path.insert(0, str(tools))
spec = importlib.util.spec_from_file_location("powercut_collector", tools / "collect_powercut.py")
collector = importlib.util.module_from_spec(spec)
spec.loader.exec_module(collector)


class PowercutProtocol(unittest.TestCase):
    def exercise(self, offset=8, missing_prior=False, wrong_torn=False, extra_boot=False):
        class FakeUART:
            def __init__(self):
                self.chunks = [b"StageCue lab3 | log_last=42\r\n", b"StageCue lab3 | log_last=42\r\n"]
                if extra_boot:
                    self.chunks.append(b"StageCue lab3 | log_last=42\r\n")
                self.chunks += [b"t_ms=0 mode=wait log_err=0 rx_drop=0\r\n", b"event=1 t_ms=100 stored=1\r\n"]
                self.chunks += [f"t_ms={n} mode=show log_err=0 rx_drop=0\r\n".encode()
                                for n in range(5000, 150001, 5000)]
            def __enter__(self): return self
            def __exit__(self, *args): pass
            def read(self, size): return self.chunks.pop(0) if self.chunks else b""
            def write(self, data):
                if data == b"cut slots\n":
                    event = "ffffffff" if offset==8 else "00000001"
                    seal = "12345678" if wrong_torn else "ffffffff"
                    self.chunks.append(f"TORN page=0 slot=42 number=43 uptime=1250 event={event} seal={seal}\r\n".encode())
                if data == b"log\n":
                    self.chunks.append(b"log begin last=43\r\n")
                    self.chunks += [f"log n={n} t_ms={100+(n-1)*10} event={1+(n-1)%6}\r\n".encode()
                                    for n in range(1,43) if not (missing_prior and n==20)]
                    self.chunks += [b"log n=43 t_ms=100 event=1\r\n", b"log end\r\n"]
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            elf = root / "synthetic-host-only.elf"
            elf.write_bytes(b"host fixture only")
            clock = iter(n*.1 for n in range(10000))
            argv = ["collect_powercut.py", "--port", "48504", "--out", str(root/"out"),
                    "--elf", str(elf), "--cut-offset", str(offset)]
            with patch.object(sys,"argv",argv), patch.object(collector.time,"monotonic",side_effect=lambda:next(clock)), \
                    patch.object(collector.serial,"serial_for_url",return_value=FakeUART()):
                result = collector.main()
            return result, json.loads((root/"out/powercut.result.json").read_text())

    def test_byte8_reset_prior_records_and_new_append(self):
        self.assertEqual(self.exercise()[0],0)

    def test_byte12_reset_prior_records_and_new_append(self):
        self.assertEqual(self.exercise(offset=12)[0],0)

    def test_missing_prior_record_fails(self):
        self.assertEqual(self.exercise(missing_prior=True)[0],1)

    def test_missing_torn_signature_fails(self):
        self.assertEqual(self.exercise(wrong_torn=True)[0],1)

    def test_unexpected_third_boot_fails(self):
        self.assertEqual(self.exercise(extra_boot=True)[0],1)


if __name__=="__main__":
    unittest.main()
