#!/usr/bin/env python3
"""Capture one standalone OS diagnostic, including expected fatal hooks."""
import argparse
import hashlib
import json
from pathlib import Path
import re
import time

import serial


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--port", type=int, required=True)
    parser.add_argument("--out", type=Path, required=True)
    parser.add_argument("--elf", type=Path, required=True)
    parser.add_argument("--mode", required=True)
    args = parser.parse_args()
    args.out.mkdir(parents=True, exist_ok=True)
    text = ""
    commands = []
    begun = time.monotonic()
    next_isr = None
    isr_sent = 0
    state = "timeout"
    with serial.serial_for_url(f"rfc2217://127.0.0.1:{args.port}", 115200, timeout=.01) as uart, \
            (args.out / "uart.raw").open("wb", buffering=0) as raw:
        while time.monotonic()-begun < 45:
            chunk = uart.read(4096)
            if chunk:
                raw.write(chunk)
                text += chunk.decode(errors="replace")
            now = time.monotonic()
            if args.mode == "isr" and "BENCH start" in text:
                if next_isr is None:
                    next_isr = now+.1
                if isr_sent < 30 and now >= next_isr:
                    uart.write(b"x")
                    commands.append({"byte": "x", "host_elapsed_s": now-begun})
                    isr_sent += 1
                    next_isr += .25
            if "BENCH done\r\n" in text or "BENCH stack done\r\n" in text:
                state = "completed"
                break
            if re.search(r"FATAL [^\r\n]+\r?\n", text):
                state = "fatal_observed"
                break
    trials = [{"trial": int(a), "latency": int(b), "unit": c}
              for a, b, c in re.findall(r"BENCH trial=(\d+) latency=(\d+) unit=(\w+)", text)]
    result = {"mode": args.mode, "state": state, "trials": trials,
              "host_elapsed_s": time.monotonic()-begun, "commands": commands,
              "elf_sha256": hashlib.sha256(args.elf.read_bytes()).hexdigest(),
              "uart_sha256": hashlib.sha256((args.out / "uart.raw").read_bytes()).hexdigest(),
              "fatal": re.findall(r"FATAL ([^\r\n]+)", text)}
    (args.out / "bench.result.json").write_text(json.dumps(result, indent=2) + "\n")
    print(json.dumps({k: v for k, v in result.items() if k not in ("trials", "commands")}, indent=2))
    return 0 if state != "timeout" else 1


if __name__ == "__main__":
    raise SystemExit(main())
