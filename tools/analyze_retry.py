#!/usr/bin/env python3
"""Measure failed IMU probe spacing from task-code widths in fixture mode 6."""
import argparse
from collections import defaultdict
import hashlib
import json
from pathlib import Path
from analyze_stage import read_vcd, stats


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("run", type=Path)
    parser.add_argument("--threshold-us", type=float, default=400)
    args = parser.parse_args()
    run = args.run
    diagram = json.loads((run / "diagram.json").read_text())
    assert next(p for p in diagram["parts"] if p["id"] == "fixture")["attrs"]["mode"] == "6"
    edges, end = read_vcd(run / "capture.vcd")
    updates = defaultdict(dict)
    for bit, channel in enumerate(("D2", "D3", "D7")):
        for time, value in edges[channel]:
            updates[time][bit] = value
    values = [0, 0, 0]
    previous = 0
    segments = []
    for time, changes in sorted(updates.items()):
        if sum(value << bit for bit, value in enumerate(values)) == 3:
            segments.append((previous, time))
        for bit, value in changes.items():
            values[bit] = value
        previous = time
    trials, intervals, probe_widths, skipped_widths = [], [], [], []
    for start_ms in range(300500, 600000, 20000):
        lo, hi = start_ms * 1_000_000, (start_ms + 1500) * 1_000_000
        if hi > end:
            continue
        inside = [(a, (b-a)/1000) for a, b in segments if lo <= a < b <= hi]
        probes = [(a, width) for a, width in inside if width > args.threshold_us]
        skips = [width for _, width in inside if width <= args.threshold_us]
        gaps = [(b[0]-a[0])/1_000_000 for a, b in zip(probes, probes[1:])]
        trials.append({"NACK_window_ms": [start_ms, start_ms+1500],
            "classified_probes_ms_us": [(a/1_000_000, width) for a, width in probes],
            "spacing_ms": gaps, "short_segment_count": len(skips)})
        intervals.extend(gaps)
        probe_widths.extend(width for _, width in probes)
        skipped_widths.extend(skips)
    result = {"method": "GPIO code3 segments wholly inside known fixture-mode6 NACK windows; width separates failed bus probes from skipped20ms polls",
        "scope": "Task-code bracket includes interrupt/kernel time. Classification is tied to the saved IMU retry branch and known input contract; this is not a direct SCL waveform or pure bus duration.",
        "threshold_us": args.threshold_us, "trials": trials, "spacing_ms": stats(intervals),
        "classified_probe_width_us": stats(probe_widths), "short_segment_width_us": stats(skipped_widths),
        "hashes": {name: hashlib.sha256((run/name).read_bytes()).hexdigest() for name in
            ("capture.vcd", "diagram.json", "firmware.elf", "stage-fixture.chip.c", "stage-fixture.chip.wasm")},
        "analyzer_sha256": hashlib.sha256(Path(__file__).read_bytes()).hexdigest()}
    (run / "retry-analysis.json").write_text(json.dumps(result, indent=2)+"\n")
    print(json.dumps({key: value for key, value in result.items() if key != "trials"}))


if __name__ == "__main__":
    main()
