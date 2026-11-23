#!/usr/bin/env python3
"""Match the actual flash-call/PIR echo with ordered journal acknowledgements."""
import argparse
from bisect import bisect_right
import hashlib
import json
from pathlib import Path
import re
from analyze_stage import read_vcd, ranges, stats, uart_lines


def main():
    p = argparse.ArgumentParser()
    p.add_argument("run", type=Path)
    p.add_argument("--end-ms", type=int, default=150000)
    p.add_argument("--log-marker", action="store_true")
    a = p.parse_args()
    e, end = read_vcd(a.run/"capture.vcd")
    text = (a.run/"uart.raw").read_text(errors="replace")
    events = [tuple(map(int, row)) for row in re.findall(r"^event=(\d+) t_ms=(\d+) stored=(\d+)\r?$", text, re.M)]
    flash = ranges(e["D6"])
    decoded = list(uart_lines(e["D1"], end))
    native_events = [tuple(map(int, match.groups())) for t, line in decoded
                     if (match := re.fullmatch(r"event=(\d+) t_ms=(\d+) stored=(\d+)", line))]
    led = [t for t, v in e["D0"] if v]
    rows = []
    for t, value in e["D4"]:
        if not value or t > a.end_ms*1_000_000:
            continue
        index = next((n for n, (lo, hi) in enumerate(flash) if lo <= t < hi), None)
        kind = events[index][0] if index is not None and index < len(events) else None
        stored = events[index][2] if index is not None and index < len(events) else None
        j = bisect_right(led, t)
        response = led[j] if j < len(led) and led[j] <= min(end, t+500_000_000) else None
        rows.append({"PIR_ns": t, "inside_actual_flash_call": index is not None,
                     "append_ordinal": index, "append_event_kind": kind,
                     "append_stored": stored,
                     "WAIT_append_requires_LED": kind == 2,
                     "LED_ns": response if kind == 2 else None,
                     "latency_ms": (response-t)/1_000_000 if response is not None and kind == 2 else None})
    eligible = [r for r in rows if r["WAIT_append_requires_LED"]]
    successful = [r for r in eligible if r["append_stored"] == 1]
    result = {"PIR_echoes": rows, "eligible_WAIT_appends": len(eligible),
              "latency_ms": stats([r["latency_ms"] for r in eligible if r["latency_ms"] is not None]),
              "missing_LED": sum(r["LED_ns"] is None for r in eligible),
              "deadline_failures": sum(r["latency_ms"] is None or r["latency_ms"] > 40 for r in eligible),
              "successful_WAIT_writes": len(successful),
              "successful_write_latency_ms": stats([r["latency_ms"] for r in successful if r["latency_ms"] is not None]),
              "successful_write_deadline_failures": sum(r["latency_ms"] is None or r["latency_ms"] > 40 for r in successful),
              "native_and_RFC_event_prefix_identical": native_events[:len(events)] == events,
              "flash_call_us": stats([(hi-lo)/1000 for lo, hi in flash if lo < a.end_ms*1_000_000]),
              "captured_flash_calls": len(flash), "UART_acknowledged_events": len(events),
              "method": "one append pulse per FIFO acknowledgement; select event2 WAIT writes; event3 MOVE echoes intentionally ignored; require physical PIR inside PA6 bracket; no artificial flash delay",
              "hashes": {n: hashlib.sha256((a.run/n).read_bytes()).hexdigest() for n in ("capture.vcd", "uart.raw", "firmware.elf")},
              "analyzer_sha256": hashlib.sha256(Path(__file__).read_bytes()).hexdigest()}
    if a.log_marker:
        logs = ranges(e["D3"])
        lines = [(t, text) for t, text in decoded if text.startswith("log begin") or text == "log end"]
        result["log_active_marker"] = {"intervals_ns": logs, "decoded_delimiters": lines,
            "all_delimiters_inside_marker": bool(lines) and all(any(lo <= t < hi for lo, hi in logs) for t, text in lines),
            "headers_inside_marker": all(any(lo <= t < hi for lo, hi in logs) for t, text in lines if text.startswith("log begin")),
            "end_tail_after_software_return_us": stats([(t-min((hi for lo, hi in logs), key=lambda hi: abs(hi-t)))/1000 for t, text in lines if text == "log end"]),
            "scope": "software log lifetime; compare measured final UART tail separately from API return"}
    (a.run/"LONG-analysis.json").write_text(json.dumps(result, indent=2)+"\n")
    print(json.dumps({k: v for k, v in result.items() if k != "PIR_echoes"}))


if __name__ == "__main__":
    main()
