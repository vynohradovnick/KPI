#!/usr/bin/env python3
"""Validate standalone OS observations; retain measured values on failure."""
import argparse
import hashlib
import json
from pathlib import Path
import re
from analyze_stage import read_vcd, uart_lines, stats


def validate(text, mode):
    trials = [(int(n), int(v), unit) for n, v, unit in
              re.findall(r"BENCH trial=(\d+) latency=(\d+) unit=(\w+)", text)]
    fatal = re.findall(r"FATAL ([^\r\n]+)", text)
    complete = "BENCH done" in text
    checks = {}
    observations = {"trials": trials, "fatal": fatal}
    if mode in ("mutex", "binary", "switch", "isr"):
        unit = "us" if mode in ("switch", "isr") else "ms"
        checks = {"thirty_ordered_trials": [n for n, _, _ in trials] == list(range(30)),
                  "unit": bool(trials) and all(u == unit for _, _, u in trials),
                  "completed": complete, "no_fatal": not fatal}
        observations["latency_" + unit] = stats([v for _, v, u in trials if u == unit])
    elif mode == "starvation":
        rows = [tuple(map(int, row)) for row in re.findall(
            r"BENCH starvation=(\d+) elapsed_ms=(\d+) low_delta=(\d+) idle_delta=(\d+)", text)]
        observations["starvation"] = rows
        checks = {"thirty_ordered_trials": [r[0] for r in rows] == list(range(30)),
                  "busy_interval": bool(rows) and all(r[1] >= 200 for r in rows),
                  "low_and_idle_starved": bool(rows) and all(r[2:] == (0, 0) for r in rows),
                  "completed": complete, "no_fatal": not fatal}
    elif mode == "queue":
        rows = [tuple(map(int, row)) for row in re.findall(
            r"BENCH queue sent=(\d+) kept=(\d+) dropped=(\d+) timeout=(\d+) wait_ms=(\d+)", text)]
        observations["queue"] = rows
        checks = {"accounted": len(rows) == 1 and rows[0][:4] == (100, 4, 96, 1),
                  "bounded_timeout": len(rows) == 1 and 20 <= rows[0][4] < 100,
                  "completed": complete, "no_fatal": not fatal}
    elif mode == "heap":
        checks = {"malloc_hook_observed": "heap exhausted" in fatal}
    elif mode.startswith("stack"):
        configs = re.findall(r"BENCH stack words=(\d+) check=(\d+)", text)
        observations["stack_configs"] = configs
        observations["continued_hwm"] = [int(x) for x in re.findall(r"BENCH stack continued hwm=(\d+)", text)]
        if mode == "stack-ref":
            checks = {"configuration": len(configs) == 1 and configs[0][1] == "2",
                      "continued": len(observations["continued_hwm"]) == 1,
                      "completed": "BENCH stack done" in text, "no_fatal": not fatal}
        elif mode == "stack-on":
            checks = {"configuration": len(configs) == 1 and configs[0][1] == "2",
                      "overflow_hook_observed": "stack overflow" in fatal}
        else:
            # With checks disabled, the observation is the result, not an expected safe outcome.
            checks = {"configuration": len(configs) == 1 and configs[0][1] == "0",
                      "terminal_observation": "BENCH stack done" in text or bool(fatal)}
    else:
        raise ValueError("Unknown diagnostic mode")
    return {"status": "verified" if all(checks.values()) else "failed",
            "checks": checks, "observations": observations}


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("mode")
    parser.add_argument("--uart", type=Path, required=True)
    parser.add_argument("--vcd", type=Path)
    parser.add_argument("--uart-channel", default="D6")
    parser.add_argument("--out", type=Path, required=True)
    args = parser.parse_args()
    raw_text = args.uart.read_text(errors="replace")
    text = raw_text
    hashes = {"uart": hashlib.sha256(args.uart.read_bytes()).hexdigest(),
              "analyzer": hashlib.sha256(Path(__file__).read_bytes()).hexdigest()}
    if args.vcd:
        edges, end = read_vcd(args.vcd)
        decoded = "\n".join(line for _, line in uart_lines(edges[args.uart_channel], end))
        args.out.with_suffix(".decoded.txt").write_text(decoded + "\n")
        hashes["vcd"] = hashlib.sha256(args.vcd.read_bytes()).hexdigest()
        # A complete native stream also includes early startup/fatal rows missed at RFC connection.
        text = decoded
    result = validate(text, args.mode)
    result.update({"mode": args.mode, "hashes": hashes,
                   "method": "native UART decode" if args.vcd else "RFC2217 UART",
                   "RFC_validation": validate(raw_text, args.mode)})
    args.out.write_text(json.dumps(result, indent=2) + "\n")
    print(json.dumps({"status": result["status"], "checks": result["checks"]}))


if __name__ == "__main__":
    main()
