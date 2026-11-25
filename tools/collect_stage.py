#!/usr/bin/env python3
"""Collect one uninterrupted MCU-clock run. No simulator restart is performed."""
import argparse
import hashlib
import json
import re
import time
from pathlib import Path

import serial


def save(path, value):
    temp = path.with_suffix(path.suffix + ".tmp")
    temp.write_text(json.dumps(value, ensure_ascii=False, indent=2) + "\n")
    temp.replace(path)


def validate_journal(events, records, last, initial_last=0, acknowledged_at_header=None):
    if last is None:
        return False, "final journal header missing"
    successes = [(kind, stamp) for kind, stamp, stored in events if stored == 1]
    acknowledged = len(successes) if acknowledged_at_header is None else acknowledged_at_header
    if not initial_last + acknowledged <= last <= initial_last + len(successes):
        return False, "journal latest number differs from successful event count"
    first = max(1, ((last-1)//128-1)*128+1) if last else 1
    if [number for number, stamp, kind in records] != list(range(first, last+1)):
        return False, "journal readback has a missing, repeated or unordered record"
    if any((kind, stamp) != successes[number-initial_last-1]
           for number, stamp, kind in records if number > initial_last):
        return False, "journal records differ from event stream"
    return True, ""


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--port", type=int, required=True)
    parser.add_argument("--out", type=Path, required=True)
    parser.add_argument("--elf", type=Path, required=True)
    parser.add_argument("--mcu-ms", type=int, default=3_605_000)
    parser.add_argument("--scenario", type=Path)
    parser.add_argument("--allow-rx-drop", action="store_true")
    parser.add_argument("--initial-last", type=int, default=0)
    parser.add_argument("--passive", action="store_true", help="MCU-timed fixture owns all UART input")
    args = parser.parse_args()
    if args.passive and args.scenario:
        parser.error("passive input cannot also run a host UART scenario")
    args.out.mkdir(parents=True, exist_ok=True)
    scenario = json.loads(args.scenario.read_text()) if args.scenario else []
    scenario.sort(key=lambda item: item["at_ms"])
    commands, statuses, events, records = [], [], [], []
    memory_snapshots, task_snapshots, task_details, queue_snapshots, os_snapshots = [], [], [], [], []
    boots = gaps = errors = rx_drops = 0
    flood = None
    control_pause = None
    control_pauses = []
    first = last = None
    memory_at = 0
    position = 0
    tail = bytearray()
    started = activity = time.monotonic()
    state = "running"
    detail = ""
    ending = False
    final_queries_sent = False
    drain_until = None
    log_complete = False
    final_log_started = False
    final_last = None
    final_acknowledged = None
    final_at = None
    hashes = {"elf": hashlib.sha256(args.elf.read_bytes()).hexdigest()}
    save(args.out / "identity.json", {"elf": str(args.elf.resolve()), "sha256": hashes,
         "port": args.port, "target_mcu_ms": args.mcu_ms,
         "initial_last": args.initial_last,
         "input_mode": "MCU-timed fixture; no host TX" if args.passive else "host UART",
         "scenario": scenario, "collector": hashlib.sha256(Path(__file__).read_bytes()).hexdigest()})
    try:
        with serial.serial_for_url(f"rfc2217://127.0.0.1:{args.port}", 115200,
                                   timeout=0.005) as uart, \
                (args.out / "uart.raw").open("wb", buffering=0) as raw, \
                (args.out / "commands.jsonl").open("w", buffering=1) as sent:
            def send(command, repeats=1):
                if args.passive:
                    return
                payload = (command + "\n").encode() * repeats
                uart.write(payload)
                item = {"mcu_observed_ms": last, "host_elapsed_s": time.monotonic()-started,
                        "command": command, "repeats": repeats}
                sent.write(json.dumps(item) + "\n")
                commands.append(item)
            send("status")
            while True:
                chunk = uart.read(8192)
                now = time.monotonic()
                if chunk:
                    activity = now
                    raw.write(chunk)
                    tail.extend(chunk)
                    while b"\n" in tail:
                        line, _, rest = tail.partition(b"\n")
                        tail = bytearray(rest)
                        text = line.decode(errors="replace").strip()
                        if "StageCue lab" in text:
                            boots += 1
                            if boots > 1:
                                raise ValueError("a second boot breaks continuity")
                        match = re.match(r"t_ms=(\d+) mode=", text)
                        if match:
                            stamp = int(match[1])
                            if first is None:
                                first = stamp
                            if last is not None and stamp < last:
                                raise ValueError("MCU time moved backwards")
                            if last is not None and stamp-last > 10_100:
                                gaps += 1
                            last = stamp
                            statuses.append(stamp)
                            faults = re.search(r"log_err=(\d+) rx_drop=(\d+)", text)
                            if faults:
                                errors = max(errors, int(faults[1]))
                                rx_drops = max(rx_drops, int(faults[2]))
                            if last-first >= 180_000 and not (args.out / "first3min.json").exists():
                                save(args.out / "first3min.json", {"mcu_elapsed_ms": last-first,
                                     "statuses": len(statuses), "gaps": gaps, "storage_errors": errors,
                                     "state": "verified" if not gaps and not errors else "failed"})
                        event = re.match(r"event=(\d+) t_ms=(\d+) stored=(\d+)", text)
                        if event:
                            events.append(tuple(map(int, event.groups())))
                        header = re.fullmatch(r"log begin last=(\d+)", text)
                        if header and ending and final_queries_sent:
                            final_log_started = True
                            final_last = int(header[1])
                            final_acknowledged = sum(stored == 1 for kind, stamp, stored in events)
                            records.clear()
                        record = re.match(r"log n=(\d+) t_ms=(\d+) event=(\d+)", text)
                        if record and final_log_started:
                            records.append(tuple(map(int, record.groups())))
                        if text == "log end" and ending and final_log_started:
                            log_complete = True
                        if text.startswith("HEAP "):
                            memory_snapshots.append({key: int(value) for key, value in re.findall(r"(\w+)=(\d+)", text)})
                        os_task = re.fullmatch(r"OS task=(\S+) runtime_ms=(\d+) total_ms=(\d+) free_min_words=(\d+) prio=(\d+)", text)
                        if os_task:
                            os_snapshots.append({"name": os_task[1], **dict(zip(("runtime_ms", "total_ms", "free_min_words", "prio"), map(int, os_task.groups()[1:])))})
                        task = re.fullmatch(r"task=(\w+) n=(\d+) miss=(\d+) late_max_ms=(\d+) work_max_us=(\d+)", text)
                        if task:
                            task_snapshots.append({"name": task[1], **dict(zip(("n", "miss", "late_max_ms", "work_max_us"), map(int, task.groups()[1:])))})
                        if text.startswith("detail="):
                            task_details.append(text)
                        if text.startswith("drops "):
                            queue_snapshots.append({key: int(value) for key, value in re.findall(r"(\w+)=(\d+)", text)})
                        if text.startswith("FATAL"):
                            raise ValueError(text)
                if last is not None:
                    elapsed = last-first
                    while not ending and position < len(scenario) and elapsed >= scenario[position]["at_ms"]:
                        item = scenario[position]
                        if "rate_hz" in item:
                            flood = {**item, "next": now,
                                     "end": now+item["duration_ms"]/1000 if "duration_ms" in item else None,
                                     "end_mcu": item["at_ms"]+item["duration_mcu_ms"] if "duration_mcu_ms" in item else None}
                        elif "pause_flood_ms" in item:
                            control_pause={**item,"send_at":now+item.get("delay_command_ms",0)/1000,
                                           "resume_at":now+item["pause_flood_ms"]/1000,"sent":False}
                            control_pauses.append({"begin_host_elapsed_s":now-started,"begin_mcu_observed_ms":last,
                                                   "duration_host_ms":item["pause_flood_ms"],"command":item["command"]})
                        else:
                            send(item["command"], item.get("repeats", 1))
                        position += 1
                    if elapsed >= memory_at and not ending:
                        send("heap"); memory_at += 60_000
                    if elapsed >= args.mcu_ms and not ending:
                        ending = True
                        if not args.passive and (flood is not None or rx_drops):
                            drain_until = last + 1000
                            send("")
                        flood = None
                        control_pause = None
                    if ending and not final_queries_sent and (drain_until is None or last >= drain_until):
                        final_queries_sent = True
                        final_at = now
                        if drain_until is not None:
                            send("")
                        send("metrics"); send("tasks"); send("heap"); send("log")
                    if ending and log_complete and final_at is not None and now-final_at >= 2:
                        state = "verified" if not gaps and not errors else "failed"
                        break
                if control_pause:
                    if not control_pause["sent"] and now>=control_pause["send_at"]:
                        send(control_pause["command"],control_pause.get("repeats",1));control_pause["sent"]=True
                    if now>=control_pause["resume_at"]:
                        control_pauses[-1].update(end_host_elapsed_s=now-started,end_mcu_observed_ms=last)
                        control_pause=None
                        if flood:flood["next"]=now+1/flood["rate_hz"]
                if flood and now >= flood["next"] and not control_pause:
                    if ((flood["end"] is not None and now >= flood["end"])
                            or (flood["end_mcu"] is not None and last-first>=flood["end_mcu"])):
                        flood = None
                    else:
                        sequence = flood.get("commands", [flood.get("command", "status")])
                        index = flood.get("command_index", 0)
                        send(sequence[index % len(sequence)])
                        flood["command_index"] = index + 1
                        flood["next"] += 1/flood["rate_hz"]
                if now-activity > 60:
                    raise TimeoutError("no UART progress for 60 host seconds; MCU duration unproved")
                if ending and final_at is not None and now-final_at > 90:
                    raise TimeoutError("final journal readback did not finish")
    except Exception as exc:
        state, detail = "failed", str(exc)
    elapsed = last-first if first is not None and last is not None else 0
    if elapsed < args.mcu_ms:
        state = "failed"
    if rx_drops and not args.allow_rx_drop:
        state = "failed"
        detail += " unexpected RX drops"
    if any(any(row.get(key, 0) for key in ("inbox", "journal", "result")) for row in queue_snapshots):
        state = "failed"
        detail += " an application queue lost messages"
    if not memory_snapshots or not task_snapshots:
        state = "failed"
        detail += " required memory or task measurements missing"
    # Each returned record must match an emitted event; not all events need fit in circular flash.
    matching = sum((event, stamp, 1) in events for _, stamp, event in records)
    journal_ok, journal_detail = validate_journal(events, records, final_last, args.initial_last, final_acknowledged)
    if not journal_ok:
        state = "failed"
        detail += " " + journal_detail
    if not log_complete:
        state = "failed"
    raw_path = args.out / "uart.raw"
    save(args.out / "S2.result.json", {"state": state, "detail": detail,
        "mcu_start_ms": first, "mcu_end_ms": last, "mcu_elapsed_ms": elapsed,
        "target_mcu_ms": args.mcu_ms, "status_count": len(statuses), "boot_lines_observed": boots,
        "input_mode": "MCU-timed fixture; no host TX" if args.passive else "host UART",
        "status_gaps": gaps, "storage_errors": errors, "event_count": len(events),
        "rx_drops": rx_drops,
        "journal_records": len(records), "journal_records_matched": matching,
        "journal_last": final_last, "initial_last": args.initial_last, "journal_validation": journal_ok,
        "events_acknowledged_at_log_header": final_acknowledged,
        "successful_events_after_log_snapshot": sum(stored == 1 for kind, stamp, stored in events) - (final_last-args.initial_last) if final_last is not None else None,
        "memory_snapshots": memory_snapshots, "task_snapshots": task_snapshots,
        "task_details": task_details, "queue_snapshots": queue_snapshots, "os_snapshots": os_snapshots,
        "log_complete": log_complete, "elf_sha256": hashes["elf"],
        "control_pauses": control_pauses,
        "raw_sha256": hashlib.sha256(raw_path.read_bytes()).hexdigest() if raw_path.exists() else None,
        "host_elapsed_s": time.monotonic()-started})
    return 0 if state == "verified" else 1


if __name__ == "__main__":
    raise SystemExit(main())
