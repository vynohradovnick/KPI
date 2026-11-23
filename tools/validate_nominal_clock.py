#!/usr/bin/env python3
"""Compare nominal SHOW timestamps with independent LED edges and native duration."""
import argparse
import hashlib
import json
from pathlib import Path
import re
from statistics import mean
from analyze_stage import read_vcd


def calibrate(mcu_ms, led_ms, capture_end_ms, mcu_start_ms, mcu_end_ms):
    if len(mcu_ms) < 30 or len(led_ms) < len(mcu_ms):
        return {"state": "failed", "reason": "fewer than30 paired nominal SHOW events"}
    y = led_ms[:len(mcu_ms)]
    xmean, ymean = mean(mcu_ms), mean(y)
    denominator = sum((x-xmean)**2 for x in mcu_ms)
    if denominator == 0:
        return {"state": "failed", "reason": "no MCU time span"}
    slope = sum((x-xmean)*(v-ymean) for x, v in zip(mcu_ms, y)) / denominator
    offset = ymean-slope*xmean
    residual = max(abs(v-(slope*x+offset)) for x, v in zip(mcu_ms, y))
    start = slope*mcu_start_ms+offset
    finish = slope*mcu_end_ms+offset
    # Use observed calibration uncertainty at both ends; host elapsed is not used.
    covered = min(capture_end_ms, finish)-max(0, start)-2*residual
    return {"state": "verified" if slope > 0 and covered >= 3_600_000 else "failed",
            "paired_events": len(mcu_ms), "native_per_MCU_scale": slope,
            "MCU_to_native_offset_ms": offset, "max_fit_residual_ms": residual,
            "predicted_native_window_ms": [start, finish],
            "conservative_native_duration_ms": covered,
            "method": "ordinal SHOW/LED pairs in bright nominal scenario; fit residual deducted twice; no host duration"}


def main():
    p = argparse.ArgumentParser()
    p.add_argument("run", type=Path)
    p.add_argument("--led-channel", default="D0")
    a = p.parse_args()
    raw = (a.run/"uart.raw").read_text(errors="replace")
    result = json.loads((a.run/"S2.result.json").read_text())
    edges, end = read_vcd(a.run/"capture.vcd")
    times = [int(t) for t in re.findall(r"^event=1 t_ms=(\d+) stored=1\r?$", raw, re.M)]
    rises = [t/1_000_000 for t, value in edges[a.led_channel] if value]
    check = calibrate(times, rises, end/1_000_000, result["mcu_start_ms"], result["mcu_end_ms"])
    check["collector_verified"] = result["state"] == "verified" and result["mcu_elapsed_ms"] >= 3_600_000
    if not check["collector_verified"]:
        check["state"] = "failed"
    check["hashes"] = {name: hashlib.sha256((a.run/name).read_bytes()).hexdigest()
                       for name in ("uart.raw", "capture.vcd", "S2.result.json")}
    check["analyzer_sha256"] = hashlib.sha256(Path(__file__).read_bytes()).hexdigest()
    (a.run/"clock-validation.json").write_text(json.dumps(check, indent=2)+"\n")
    print(json.dumps(check))


if __name__ == "__main__":
    main()
