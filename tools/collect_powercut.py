#!/usr/bin/env python3
"""Validate the deliberate two-boot flash diagnostic, never a continuous S2."""
import argparse
import hashlib
import re
import time
from pathlib import Path

import serial
from collect_stage import save, validate_journal


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--port", type=int, required=True)
    parser.add_argument("--out", type=Path, required=True)
    parser.add_argument("--elf", type=Path, required=True)
    parser.add_argument("--mcu-ms", type=int, default=150000)
    parser.add_argument("--cut-offset", type=int, choices=[8, 12], required=True)
    args = parser.parse_args()
    args.out.mkdir(parents=True, exist_ok=True)
    boots, events, records, torn, statuses, commands = [], [], [], [], [], []
    first = last = snapshot_last = snapshot_ack = None
    final = complete = False
    activity = begun = time.monotonic()
    final_at = None
    state, detail = "failed", ""
    errors = drops = 0
    tail = bytearray()
    try:
        with serial.serial_for_url(f"rfc2217://127.0.0.1:{args.port}", 115200, timeout=.005) as uart, \
                (args.out / "uart.raw").open("wb", buffering=0) as raw:
            def send(text):
                uart.write((text+"\n").encode())
                commands.append({"command": text, "boot": len(boots), "mcu_observed_ms": last,
                                 "host_elapsed_s": time.monotonic()-begun})
            while True:
                chunk = uart.read(8192)
                now = time.monotonic()
                if chunk:
                    raw.write(chunk)
                    tail.extend(chunk)
                    activity = now
                    while b"\n" in tail:
                        line, _, rest = tail.partition(b"\n")
                        tail = bytearray(rest)
                        text = line.decode(errors="replace").strip()
                        if "StageCue lab" in text:
                            boots.append(text)
                            if len(boots)>2:
                                raise ValueError("unexpected third boot")
                            first = last = None
                            if len(boots)==2:
                                send("cut slots"); send("status")
                        value = re.match(r"t_ms=(\d+) mode=", text)
                        if value and len(boots)==2:
                            stamp = int(value[1])
                            if last is not None and (stamp<last or stamp-last>10100):
                                raise ValueError("unexpected discontinuity after intentional reset")
                            first = stamp if first is None else first
                            last = stamp
                            statuses.append(stamp)
                            counters = re.search(r"log_err=(\d+) rx_drop=(\d+)", text)
                            if counters:
                                errors=max(errors,int(counters[1])); drops=max(drops,int(counters[2]))
                        value = re.fullmatch(r"event=(\d+) t_ms=(\d+) stored=(\d+)", text)
                        if value:
                            events.append(tuple(map(int,value.groups())))
                        value = re.fullmatch(r"TORN page=(\d+) slot=(\d+) number=(\d+) uptime=(\d+) event=([0-9a-f]+) seal=([0-9a-f]+)", text)
                        if value:
                            torn.append({"page":int(value[1]),"slot":int(value[2]),"number":int(value[3]),
                                         "uptime_ms":int(value[4]),"event":int(value[5],16),"seal":int(value[6],16)})
                        value = re.fullmatch(r"log begin last=(\d+)",text)
                        if value and final:
                            snapshot_last=int(value[1]);snapshot_ack=sum(e[2]==1 for e in events);records.clear()
                        value = re.fullmatch(r"log n=(\d+) t_ms=(\d+) event=(\d+)",text)
                        if value and snapshot_last is not None:
                            records.append(tuple(map(int,value.groups())))
                        if text=="log end" and snapshot_last is not None:
                            complete=True
                        if text.startswith("FATAL"):
                            raise ValueError(text)
                if last is not None and last-first>=args.mcu_ms and not final:
                    final=True;final_at=now
                    send("cut slots");send("heap");send("metrics");send("tasks");send("log")
                if complete and now-final_at>=2:
                    state="verified"
                    break
                if now-activity>60 or (final and now-final_at>90):
                    raise TimeoutError("powercut diagnostic UART/final readback stalled")
    except Exception as exc:
        detail=str(exc)
    journal_ok, journal_detail = validate_journal(events,records,snapshot_last,42,snapshot_ack)
    old = [(number,stamp,event) for number,stamp,event in records if number<=42]
    expected = [(number,100+(number-1)*10,1+(number-1)%6) for number in range(1,43)]
    torn_ok=any(row["number"]==43 and row["seal"]==0xffffffff
                and row["event"]==(0xffffffff if args.cut_offset==8 else 1) for row in torn)
    elapsed=last-first if first is not None and last is not None else 0
    if not (len(boots)==2 and elapsed>=args.mcu_ms and complete and journal_ok
            and old==expected and torn_ok and snapshot_last>42 and not errors and not drops):
        state="failed"
        detail += " "+journal_detail
    raw_path=args.out/"uart.raw"
    save(args.out/"powercut.result.json", {"state":state,"detail":detail.strip(),"scope":"deliberate retained-flash reset; not continuous S2",
        "cut_after_bytes":args.cut_offset,"boot_lines":boots,"post_reset_mcu_elapsed_ms":elapsed,
        "statuses":statuses,"torn_slots":torn,"expected_torn_observed":torn_ok,"old_records_intact":old==expected,
        "journal_validation":journal_ok,"snapshot_last":snapshot_last,"snapshot_acknowledged":snapshot_ack,
        "records":records,"events":events,"commands":commands,"storage_errors":errors,"rx_drops":drops,
        "elf_sha256":hashlib.sha256(args.elf.read_bytes()).hexdigest(),
        "raw_sha256":hashlib.sha256(raw_path.read_bytes()).hexdigest() if raw_path.exists() else None})
    return 0 if state=="verified" else 1


if __name__=="__main__":
    raise SystemExit(main())
