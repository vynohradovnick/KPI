#!/usr/bin/env python3
"""Measure the controlled NACK/SDA-low run from saved native lines and UART."""
import argparse
from bisect import bisect_right
import hashlib
import json
from pathlib import Path
import re
from analyze_stage import read_vcd, stats


def main():
    p = argparse.ArgumentParser()
    p.add_argument("run", type=Path)
    p.add_argument("--markers", action="store_true")
    a = p.parse_args()
    raw = (a.run/"uart.raw").read_text(errors="replace")
    edges, end = read_vcd(a.run/"capture.vcd")
    sda, scl = edges["D5"], edges["D7"]
    stamps = [t for t, v in sda]
    def value_at(t):
        index = bisect_right(stamps, t)-1
        return sda[index][1] if index >= 0 else 1
    lo, hi = 45_010_000_000, 64_990_000_000
    forced_low = value_at(lo) == 0 and not any(lo < t < hi and v for t, v in sda)
    phases = {}
    for name, begin, finish in (("startup_NACK", 0, 2000), ("NACK", 10000, 30000), ("SDA_low", 45000, 65000)):
        rises = [t for t, v in scl if v and begin*1_000_000 <= t < finish*1_000_000]
        groups = []
        previous = None
        for t in rises:
            if previous is None or t-previous > 100_000_000:
                groups.append(t)
            previous = t
        phases[name] = {"SCL_rises": len(rises), "attempt_group_starts_ns": groups,
                        "retry_interval_ms": stats([(b-a)/1_000_000 for a, b in zip(groups, groups[1:])])}
        if a.markers:
            diagram = json.loads((a.run/"diagram.json").read_text())
            assert any(c[:2] == ["logic:D2", "nucleo:PA1"] for c in diagram["connections"])
            assert any(c[:2] == ["logic:D3", "nucleo:PA7"] for c in diagram["connections"])
            for label, pin in (("ADC", "D2"), ("PIR_work", "D3")):
                releases = [t for t, v in edges[pin] if v and begin*1_000_000 <= t < finish*1_000_000]
                phases[name][label+"_releases"] = len(releases)
                phases[name][label+"_period_ms"] = stats([(b-a)/1_000_000 for a, b in zip(releases, releases[1:])])
    states = [dict(re.findall(r"(\w+)=([^ ]+)", line)) for line in raw.splitlines() if line.startswith("t_ms=")]
    events = [list(map(int, m)) for m in re.findall(r"^event=(\d+) t_ms=(\d+) stored=(\d+)\r?$", raw, re.M)]
    metrics = [dict(zip(("name", "n", "miss", "late_max_ms", "work_max_us"), row)) for row in re.findall(
        r"task=(\w+) n=(\d+) miss=(\d+) late_max_ms=(\d+) work_max_us=(\d+)", raw)]
    result = {"forced_SDA_low_whole_window": forced_low, "forced_window_ns": [lo, hi],
              "capture_end_ns": end, "phases": phases, "status_snapshots": states,
              "fault_recovery_events": [row for row in events if row[0] in (5, 6)],
              "periodic_task_metrics": metrics,
              "post65s_IMU_ok": any(int(s["t_ms"]) > 65000 and s.get("imu") == "ok" for s in states),
              "status_during_both_faults": {name: sum(begin <= int(s["t_ms"]) < finish and s.get("imu") == "stale" for s in states)
                                           for name, begin, finish in (("NACK", 10000, 30000), ("SDA_low", 45000, 65000))},
              "hashes": {name: hashlib.sha256((a.run/name).read_bytes()).hexdigest() for name in ("uart.raw", "capture.vcd", "firmware.elf")},
              "analyzer_sha256": hashlib.sha256(Path(__file__).read_bytes()).hexdigest(),
              "method": "native SDA level and SCL attempt groups (>100ms separation), UART states/counters; no host timing"}
    (a.run/"fault-analysis.json").write_text(json.dumps(result, indent=2)+"\n")
    print(json.dumps({k: v for k, v in result.items() if k not in ("status_snapshots", "phases")}))
    print(json.dumps({name: {k: v for k, v in row.items() if k != "attempt_group_starts_ns"} for name, row in phases.items()}))


if __name__ == "__main__":
    main()
