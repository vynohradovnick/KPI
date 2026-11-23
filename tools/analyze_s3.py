#!/usr/bin/env python3
"""Quantify S3 overlaps from two aligned native analyzers and MCU events."""
import argparse
from bisect import bisect_right
import hashlib
import json
from pathlib import Path
import re
from statistics import median
from analyze_stage import read_vcd, ranges, stats, category_times


def main():
    p = argparse.ArgumentParser()
    p.add_argument("run", type=Path)
    p.add_argument("--end-ms", type=int, default=600000)
    a = p.parse_args()
    primary, pe = read_vcd(a.run/"capture.vcd")
    secondary, se = read_vcd(a.run/"capture-os.vcd")
    end = min(pe, se, a.end_ms*1_000_000)
    channels = {name: name if name in secondary else f"D{n}" for n, name in enumerate(
        ("MOUNT", "TILT", "PIR", "TICK", "RX_ISR", "LOG_ACTIVE", "ADC", "PIR_WORK"))}
    same = {label: [(t, v) for t, v in primary[main] if t <= end] ==
                   [(t, v) for t, v in secondary[channels[label]] if t <= end]
            for label, main in (("PIR", "D4"), ("ADC", "D5"), ("PIR_WORK", "D1"))}
    text = (a.run/"uart.raw").read_text(errors="replace")
    events = [tuple(map(int, row)) for row in re.findall(r"^event=(\d+) t_ms=(\d+) stored=(\d+)\r?$", text, re.M)]
    led = [t for t, v in primary["D0"] if v]
    offsets = []
    for kind, stamp, stored in events:
        if kind == 1 and stamp*1_000_000 <= end and led:
            nearest = min(led, key=lambda t: abs(t-stamp*1_000_000))
            if abs(nearest-stamp*1_000_000) < 200_000_000:
                offsets.append(nearest-stamp*1_000_000)
    offset = median(offsets) if offsets else None
    fault = []
    start = None
    for kind, stamp, stored in events:
        if kind == 5 and start is None:
            start = stamp
        if kind == 6 and start is not None:
            if offset is not None:
                fault.append((start*1_000_000+offset+50_000_000, stamp*1_000_000+offset-50_000_000))
            start = None
    logs = ranges(secondary[channels["LOG_ACTIVE"]])
    irq = [t for t, v in secondary[channels["RX_ISR"]] if v]
    led_times = [t for t, v in primary["D0"]]
    led_values = [v for t, v in primary["D0"]]
    rows = []
    for t, value in primary["D4"]:
        if not value or t > end:
            continue
        index = bisect_right(led, t)
        response = led[index] if index < len(led) and led[index] <= min(end, t+500_000_000) else None
        before = bisect_right(led_times, t)-1
        rows.append({"PIR_ns": t, "LED_ns": response,
            "LED_already_on": before >= 0 and bool(led_values[before]),
            "latency_ms": (response-t)/1_000_000 if response is not None else None,
            "active_log": any(lo <= t < hi for lo, hi in logs),
            "IMU_stale_conservative": any(lo <= t < hi for lo, hi in fault),
            "RX_IRQ_before_and_after": any(t-50_000_000 < x < t for x in irq) and any(t < x < t+50_000_000 for x in irq)})
    tick = [(lo, hi) for lo, hi in ranges(secondary[channels["TICK"]]) if hi <= end]
    result = {"analysis_end_ns": end, "both_cover_requested_window": pe >= a.end_ms*1_000_000 and se >= a.end_ms*1_000_000,
              "duplicate_channels_identical": same, "PIR_events": rows,
              "latency_ms": stats([r["latency_ms"] for r in rows if r["latency_ms"] is not None]),
              "missing_LED_response": sum(r["LED_ns"] is None for r in rows),
              "LED_deadline_failures": sum(r["LED_already_on"] or r["latency_ms"] is None or r["latency_ms"] > 40 for r in rows),
              "log_fault_RX_PIR_overlaps": sum(r["active_log"] and r["IMU_stale_conservative"] and r["RX_IRQ_before_and_after"] for r in rows),
              "tick_width_us": stats([(hi-lo)/1000 for lo, hi in tick]),
              "tick_bracket_percent": sum(hi-lo for lo, hi in tick)*100/end,
              "categories": category_times(primary, ["D2", "D3", "D7"], 0, end),
              "MCU_to_VCD_offset_ns": offset, "offset_observations_ns": offsets,
              "fault_intervals_guarded_ns": fault, "log_operation_intervals_ns": logs,
              "scope": "PB3 brackets whole active published dump including interleavings; RX_ISR proves actual receive activity; 50ms guard on event-based stale intervals; no host arrival timing",
              "hashes": {name: hashlib.sha256((a.run/name).read_bytes()).hexdigest() for name in ("capture.vcd", "capture-os.vcd", "uart.raw", "firmware.elf")},
              "analyzer_sha256": hashlib.sha256(Path(__file__).read_bytes()).hexdigest()}
    (a.run/"S3-analysis.json").write_text(json.dumps(result, indent=2)+"\n")
    print(json.dumps({k: v for k, v in result.items() if k not in ("PIR_events", "categories", "offset_observations_ns", "log_operation_intervals_ns")}))


if __name__ == "__main__":
    main()
