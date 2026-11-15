#!/usr/bin/env python3
"""Check the fixed command/recovery scenario against the original UART contract."""
import argparse
import hashlib
import json
from pathlib import Path
import re


def analyze(text):
    lines = text.splitlines()
    counts = {name: lines.count(name) for name in ("ERR command", "ERR line", "ERR busy", "OK settling")}
    states = [dict(re.findall(r"(\w+)=([^ ]+)", line)) for line in lines if line.startswith("t_ms=")]
    errors = [int(value) for key in ("log_err", "rx_drop") for state in states
              if (value := state.get(key)) is not None]
    stale = next((n for n, state in enumerate(states) if state.get("imu") == "stale"), None)
    checks = {"invalid_and_redundant_commands": counts["ERR command"] == 3,
              "long_and_control_character_lines": counts["ERR line"] == 2,
              "only_valid_move_off_acknowledged": counts["OK settling"] == 2,
              "no_queue_rejection": counts["ERR busy"] == 0,
              "move_observed": any(state.get("mode") == "move" for state in states),
              "fault_then_recovery": stale is not None and any(state.get("imu") == "ok" for state in states[stale+1:]),
              "sensor_and_command_recovery": len(re.findall(r"^task=pir ", text, re.M)) >= 4 and bool(states) and states[-1].get("mode") == "wait",
              "no_log_or_rx_errors": bool(errors) and not any(errors),
              "journal_snapshot_completed": "log begin last=" in text and "log end" in lines}
    return {"status": "verified" if all(checks.values()) else "failed", "checks": checks,
            "counts": counts, "status_count": len(states)}


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("run", type=Path)
    args = parser.parse_args()
    raw = args.run / "uart.raw"
    result = analyze(raw.read_text(errors="replace"))
    result["hashes"] = {"uart": hashlib.sha256(raw.read_bytes()).hexdigest(),
                        "analyzer": hashlib.sha256(Path(__file__).read_bytes()).hexdigest(),
                        "elf": hashlib.sha256((args.run / "firmware.elf").read_bytes()).hexdigest()}
    (args.run / "commands-analysis.json").write_text(json.dumps(result, indent=2) + "\n")
    print(json.dumps(result))


if __name__ == "__main__":
    main()
