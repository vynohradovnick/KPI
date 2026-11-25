import importlib.util
import json
from pathlib import Path
import unittest
from unittest.mock import patch
import sys
import tempfile

source = Path(__file__).resolve().parents[1] / "tools/collect_stage.py"
spec = importlib.util.spec_from_file_location("collect_stage", source)
collector = importlib.util.module_from_spec(spec)
spec.loader.exec_module(collector)


class JournalValidation(unittest.TestCase):
    def test_empty_idle_journal(self):
        self.assertEqual(collector.validate_journal([], [], 0), (True, ""))

    def test_missing_header_rejected(self):
        self.assertFalse(collector.validate_journal([], [], None)[0])

    def test_empty_readback_after_success_rejected(self):
        self.assertFalse(collector.validate_journal([(1, 100, 1)], [], 1)[0])

    def test_missing_middle_crc_record_rejected(self):
        events = [(1, 100, 1), (2, 200, 1), (1, 300, 1)]
        records = [(1, 100, 1), (3, 300, 1)]
        self.assertFalse(collector.validate_journal(events, records, 3)[0])

    def test_latest_number_cannot_hide_lost_event(self):
        self.assertFalse(collector.validate_journal([(1, 100, 1), (2, 200, 1)], [(1, 100, 1)], 1)[0])

    def test_timestamp_mismatch_rejected(self):
        self.assertFalse(collector.validate_journal([(1, 100, 1)], [(1, 101, 1)], 1)[0])

    def test_repeated_event_cannot_replace_another_success(self):
        events = [(1, 100, 1), (2, 200, 1)]
        self.assertFalse(collector.validate_journal(events, [(1, 100, 1), (2, 100, 1)], 2)[0])

    def test_swapped_event_contents_rejected(self):
        events = [(1, 100, 1), (2, 200, 1)]
        self.assertFalse(collector.validate_journal(events, [(1, 200, 2), (2, 100, 1)], 2)[0])

    def test_existing_records_and_failed_append(self):
        events = [(1, 100, 0), (2, 200, 1)]
        records = [(1, 5, 1), (2, 10, 2), (3, 200, 2)]
        self.assertTrue(collector.validate_journal(events, records, 3, initial_last=2)[0])

    def test_append_after_log_snapshot_is_not_a_lost_record(self):
        events = [(1, 100, 1), (2, 200, 1)]
        self.assertTrue(collector.validate_journal(events, [(1, 100, 1)], 1, acknowledged_at_header=1)[0])

    def test_delayed_ack_of_record_already_in_snapshot(self):
        events = [(1, 100, 1), (2, 200, 1)]
        records = [(1, 100, 1), (2, 200, 2)]
        self.assertTrue(collector.validate_journal(events, records, 2, acknowledged_at_header=1)[0])

    def test_snapshot_cannot_omit_already_acknowledged_event(self):
        events = [(1, 100, 1), (2, 200, 1)]
        self.assertFalse(collector.validate_journal(events, [(1, 100, 1)], 1, acknowledged_at_header=2)[0])

    def test_both_pages_before_rollover(self):
        events = [(1, i * 100, 1) for i in range(1, 189)]
        records = [(i, i * 100, 1) for i in range(1, 189)]
        self.assertTrue(collector.validate_journal(events, records, 188)[0])

    def test_rollover_retains_complete_newer_page_and_written_prefix(self):
        events = [(1, i * 100, 1) for i in range(1, 301)]
        records = [(i, i * 100, 1) for i in range(129, 301)]
        self.assertTrue(collector.validate_journal(events, records, 300)[0])


class CollectorProtocol(unittest.TestCase):
    def exercise(self, missing_record, after_snapshot=False, delayed_ack=False, alternating_flood=False, mcu_flood=False, control_pause=False, passive=False, busy_tail=False):
        class FakeUART:
            def __init__(self):
                self.busy = False
                self.recovery_scheduled = False
                self.chunks = [
                    b"StageCue lab3\r\n",
                    b"t_ms=0 mode=wait log_err=0 rx_drop=0\r\n",
                    b"event=1 t_ms=100 stored=1\r\n",
                    b"t_ms=5000 mode=show log_err=0 rx_drop=0\r\n",
                    b"t_ms=10000 mode=show log_err=0 rx_drop=0\r\n"]
                if mcu_flood:self.chunks[2:2]=[b""]*60
                if alternating_flood or control_pause:self.chunks[2:2]=[b""]*30
                if passive:self.chunks.extend([
                    b"HEAP free=600 min_ever_free=600 total=8192\r\n",
                    b"task=pir n=1000 miss=0 late_max_ms=1 work_max_us=20\r\n",
                    b"log begin last=1\r\nlog n=1 t_ms=100 event=1\r\nlog end\r\n"])
            def __enter__(self): return self
            def __exit__(self, *args): pass
            def read(self, size):
                data = self.chunks.pop(0) if self.chunks else b""
                if busy_tail and data.startswith(b"t_ms=10000 "):
                    self.busy = True
                if data.startswith(b"t_ms=11000 "):
                    self.busy = False
                return data
            def write(self, data):
                if passive:raise AssertionError("host TX would interfere with MCU-timed fixture")
                if data == b"\n" and not self.recovery_scheduled:
                    self.chunks.append(b"t_ms=11000 mode=show log_err=0 rx_drop=0\r\n")
                    self.recovery_scheduled = True
                if self.busy and data in (b"metrics\n", b"tasks\n", b"heap\n", b"log\n"):
                    return
                if data == b"heap\n" or data == b"tasks\n":
                    self.chunks.append(b"HEAP c_arena=1032 c_used=1032 msp_used=888 elapsed_ms=10000 ore=0\r\n")
                if data == b"metrics\n":
                    self.chunks.append(b"task=pir n=1000 miss=0 late_max_ms=1 work_max_us=20\r\n")
                if data == b"log\n":
                    self.chunks.append(b"log begin last=2\r\n" if delayed_ack else b"log begin last=1\r\n")
                    if not missing_record:
                        self.chunks.append(b"log n=1 t_ms=100 event=1\r\n")
                    if delayed_ack:
                        self.chunks.append(b"log n=2 t_ms=200 event=2\r\n")
                        self.chunks.append(b"event=2 t_ms=200 stored=1\r\n")
                    self.chunks.append(b"log end\r\n")
                    if after_snapshot:
                        self.chunks.append(b"event=2 t_ms=200 stored=1\r\n")
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            elf = root / "synthetic-host-test.elf"
            elf.write_bytes(b"host fixture only")
            clock = iter(i * .1 for i in range(10000))
            argv = ["collect_stage.py", "--port", "48504", "--out", str(root / "out"),
                    "--elf", str(elf), "--mcu-ms", "10000"]
            if passive:argv.append("--passive")
            if alternating_flood or mcu_flood or control_pause or busy_tail:
                scenario=root/"scenario.json"
                item={"at_ms":0,"commands":["move on","move off"],"rate_hz":2}
                item.update({"duration_mcu_ms":3500} if mcu_flood else {"duration_ms":2500})
                if busy_tail:item={"at_ms":0,"command":"status","rate_hz":100,"duration_mcu_ms":10000}
                plan=[item]
                if control_pause:plan.append({"at_ms":0,"command":"marker","pause_flood_ms":700,"delay_command_ms":500})
                scenario.write_text(json.dumps(plan))
                argv += ["--scenario",str(scenario)]
            with patch.object(sys, "argv", argv), \
                    patch.object(collector.time, "monotonic", side_effect=lambda: next(clock)), \
                    patch.object(collector.serial, "serial_for_url", return_value=FakeUART()):
                result = collector.main()
            if passive:self.assertEqual((root/"out/commands.jsonl").read_text(), "")
            if alternating_flood or mcu_flood or control_pause or busy_tail:
                sent=[json.loads(line) for line in (root/"out/commands.jsonl").read_text().splitlines()]
                if mcu_flood or control_pause or busy_tail:return result,sent,json.loads((root/"out/S2.result.json").read_text())
                return result,[row["command"] for row in sent if row["command"].startswith("move ")]
            return result

    def test_final_readback_requested_and_validated(self):
        self.assertEqual(self.exercise(False), 0)

    def test_final_queries_wait_for_MCU_progress_after_flood(self):
        result, sent, summary = self.exercise(False, busy_tail=True)
        self.assertEqual(result, 0)
        self.assertTrue(summary["journal_validation"])
        final = [row for row in sent if row["command"] in ("metrics", "tasks", "log")]
        self.assertTrue(final)
        self.assertTrue(all(row["mcu_observed_ms"] >= 11000 for row in final))

    def test_final_empty_readback_fails_after_real_request(self):
        self.assertEqual(self.exercise(True), 1)

    def test_final_snapshot_then_new_event_passes(self):
        self.assertEqual(self.exercise(False, after_snapshot=True), 0)

    def test_final_snapshot_with_delayed_ack_passes(self):
        self.assertEqual(self.exercise(False, delayed_ack=True), 0)

    def test_passive_collection_never_writes_host_UART(self):
        self.assertEqual(self.exercise(False, passive=True), 0)

    def test_timed_alternating_commands_are_sent_in_order(self):
        result,commands=self.exercise(False,alternating_flood=True)
        self.assertEqual(result,0)
        self.assertGreaterEqual(len(commands),2)
        self.assertEqual(commands,[["move on","move off"][index%2] for index in range(len(commands))])

    def test_flood_duration_uses_MCU_progress_not_host_elapsed(self):
        result,commands,summary=self.exercise(False,mcu_flood=True)
        moves=[row for row in commands if row["command"].startswith("move ")]
        self.assertEqual(result,0)
        self.assertGreaterEqual(len(moves),10)
        self.assertTrue(all(row["mcu_observed_ms"]==0 for row in moves))

    def test_control_guard_delays_command_and_resumes_flood(self):
        result,commands,summary=self.exercise(False,control_pause=True)
        guard=summary["control_pauses"][0]
        marker=next(row for row in commands if row["command"]=="marker")
        moves=[row for row in commands if row["command"].startswith("move ")]
        self.assertEqual(result,0)
        self.assertGreaterEqual(marker["host_elapsed_s"]-guard["begin_host_elapsed_s"],.5)
        self.assertTrue(moves)
        self.assertGreaterEqual(moves[0]["host_elapsed_s"],guard["end_host_elapsed_s"])


if __name__ == "__main__":
    unittest.main()
