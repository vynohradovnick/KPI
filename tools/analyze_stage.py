#!/usr/bin/env python3
"""Analyze saved native VCD/UART. Capture time, never host arrival time, is used."""
import argparse
from bisect import bisect_right
from collections import defaultdict
import hashlib
import json
from pathlib import Path
from statistics import mean, median, quantiles
import re


def read_vcd(path):
    names, edges, levels = {}, defaultdict(list), {}
    now = 0
    text_scale = ""
    in_scale = False
    unit_ns = 1
    for raw in path.open():
        line = raw.strip()
        if "$timescale" in line:
            in_scale = True
        if in_scale:
            text_scale += line + " "
            if "$end" in line:
                match = re.search(r"(\d+)\s*(ps|ns|us|ms|s)", text_scale)
                if not match:
                    raise ValueError("unknown VCD timescale")
                unit_ns = int(match[1]) * {"ps": .001, "ns": 1, "us": 1000,
                                          "ms": 1_000_000, "s": 1_000_000_000}[match[2]]
                in_scale = False
        elif line.startswith("$var "):
            _, _, _, symbol, channel, *_ = line.split()
            names[symbol] = channel
        elif line.startswith("#"):
            now = round(int(line[1:]) * unit_ns)
        elif line[:1] in ("0", "1") and line[1:] in names:
            pin, value = names[line[1:]], int(line[0])
            if levels.get(pin) != value:
                edges[pin].append((now, value))
                levels[pin] = value
    return edges, now


def ranges(edges):
    return [(a, b) for (a, x), (b, y) in zip(edges, edges[1:]) if (x, y) == (1, 0)]


def stats(values):
    if not values:
        return None
    return {"n": len(values), "min": min(values), "mean": mean(values),
            "median": median(values), "max": max(values),
            "p95": quantiles(values, n=100, method="inclusive")[94] if len(values) > 1 else values[0]}


def uart_lines(edges, capture_end, baud=115200):
    if not edges:
        return
    bit = 1_000_000_000 / baud
    stamps, levels = zip(*edges)
    after = 0
    line = bytearray()
    for stamp, value in edges:
        if value or stamp < after or stamp + 9.5 * bit > capture_end:
            continue
        def level(offset):
            index = bisect_right(stamps, stamp + offset * bit) - 1
            return levels[index] if index >= 0 else 1
        if level(.5) or not level(9.5):
            continue
        byte = sum(level(1.5 + i) << i for i in range(8))
        after = stamp + 9.65 * bit
        if byte == 10:
            yield round(stamp + 9.5 * bit), line.decode(errors="replace").rstrip("\r")
            line.clear()
        elif byte == 13 or 32 <= byte < 127:
            line.append(byte)


def category_times(edges, channels, start, end):
    if not all(channel in edges for channel in channels):
        return None
    updates = defaultdict(dict)
    values = [0] * len(channels)
    for bit, channel in enumerate(channels):
        for stamp, value in edges[channel]:
            if stamp <= start:
                values[bit] = value
            elif stamp <= end:
                updates[stamp][bit] = value
    code = sum(value << bit for bit, value in enumerate(values))
    previous = start
    totals = defaultdict(int)
    switches = []
    for stamp, changed in sorted(updates.items()):
        totals[code] += stamp-previous
        for bit, value in changed.items():
            values[bit] = value
        new = sum(value << bit for bit, value in enumerate(values))
        if new != code:
            switches.append([stamp, code, new])
        code, previous = new, stamp
    totals[code] += end-previous
    return {"start_ns": start, "end_ns": end, "duration_ns": end-start,
            "time_ns": dict(totals), "percent": {code: value*100/(end-start) for code, value in totals.items()},
            "switch_count": len(switches), "first_switches": switches[:300]}


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("vcd", type=Path)
    parser.add_argument("--uart", type=Path)
    parser.add_argument("--out", type=Path, required=True)
    parser.add_argument("--uart-channel", default="D1")
    parser.add_argument("--category-channels", default="D2,D3,D7")
    parser.add_argument("--start-ms", type=float, default=0)
    parser.add_argument("--end-ms", type=float)
    args = parser.parse_args()
    edges, end = read_vcd(args.vcd)
    start = round(args.start_ms*1_000_000)
    selected_end = min(end, round(args.end_ms*1_000_000)) if args.end_ms else end
    rises = lambda pin: [t for t, value in edges[pin] if value]
    pir = [stamp for stamp in rises("D4") if start <= stamp <= selected_end]
    led = rises("D0")
    led_times = [t for t, value in edges["D0"]]
    led_levels = [value for t, value in edges["D0"]]
    flash = ranges(edges["D6"])
    pairs = []
    for stamp in pir:
        before = bisect_right(led_times, stamp) - 1
        if before >= 0 and led_levels[before]:
            continue  # A retrigger while already lit has no required new rising edge.
        index = bisect_right(led, stamp)
        response = led[index] if index < len(led) and led[index] <= selected_end and led[index] - stamp <= 500_000_000 else None
        pairs.append({"pir_ns": stamp, "led_ns": response,
                      "latency_ms": (response-stamp)/1_000_000 if response is not None else None,
                      "during_flash": any(a <= stamp < b for a, b in flash)})
    decoded = list(uart_lines(edges[args.uart_channel], end)) if args.uart_channel in edges else []
    text = args.uart.read_text(errors="replace") if args.uart else "\n".join(row for _, row in decoded)
    metrics = [dict(zip(("name", "n", "miss", "late_max_ms", "work_max_us"), m))
               for m in re.findall(r"task=(\w+) n=(\d+) miss=(\d+) late_max_ms=(\d+) work_max_us=(\d+)", text)]
    result = {"capture_end_ns": end, "analysis_window_ns": [start, selected_end],
              "capture_sha256": hashlib.sha256(args.vcd.read_bytes()).hexdigest(),
              "rising_edges": {pin: len(rises(pin)) for pin in edges},
              "pir_led_ms": stats([p["latency_ms"] for p in pairs if p["latency_ms"] is not None]),
              "missing_eligible_led": sum(p["led_ns"] is None for p in pairs),
              "pairs": pairs, "flash_us": stats([(b-a)/1000 for a, b in flash if start <= a < b <= selected_end]),
              "task_metrics": metrics, "decoded_uart_lines": len(decoded)}
    adc = [stamp for stamp in rises("D5") if start <= stamp <= selected_end]
    result["adc_period_ms"] = stats([(b-a)/1_000_000 for a, b in zip(adc, adc[1:])])
    result["categories"] = category_times(edges, args.category_channels.split(","), start, selected_end)
    args.out.write_text(json.dumps(result, indent=2) + "\n")
    args.out.with_suffix(".decoded.txt").write_text("\n".join(f"{t} {row}" for t, row in decoded) + "\n")
    summary = {k: v for k, v in result.items() if k != "pairs"}
    if summary["categories"]:
        summary["categories"] = {k: v for k, v in summary["categories"].items() if k != "first_switches"}
    print(json.dumps(summary, indent=2))


if __name__ == "__main__":
    main()
