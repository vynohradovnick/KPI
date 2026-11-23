#!/usr/bin/env python3
"""Sequential single-client test of three queued log requests and their framing."""
import argparse
import hashlib
import json
from pathlib import Path
import re
import time
import serial


def main():
    p = argparse.ArgumentParser()
    p.add_argument("--port", type=int, required=True)
    p.add_argument("--out", type=Path, required=True)
    a = p.parse_args()
    a.out.mkdir(parents=True, exist_ok=False)
    snapshots, buffer, errors = [], bytearray(), []
    started = time.monotonic()
    active = None
    with serial.serial_for_url(f"rfc2217://127.0.0.1:{a.port}", 115200, timeout=.01) as uart, \
            (a.out/"uart.raw").open("wb", buffering=0) as raw:
        uart.write(b"log\nlog\nlog\n")
        while time.monotonic()-started < 30:
            chunk = uart.read(8192)
            if chunk:
                raw.write(chunk)
                buffer.extend(chunk)
            while b"\n" in buffer:
                line, _, rest = buffer.partition(b"\n")
                buffer[:] = rest
                text = line.decode(errors="replace").strip()
                header = re.fullmatch(r"log begin last=(\d+)", text)
                row = re.fullmatch(r"log n=(\d+) t_ms=(\d+) event=(\d+)", text)
                if header:
                    if active is not None:
                        errors.append("new header before previous log end")
                    active = {"last": int(header[1]), "rows": [], "end": False}
                    snapshots.append(active)
                elif row and active is not None:
                    active["rows"].append(list(map(int, row.groups())))
                elif text == "log end" and active is not None:
                    active["end"] = True
                    active = None
            if len(snapshots) >= 3 and active is None:
                break
    for snapshot in snapshots:
        last = snapshot["last"]
        first = max(1, ((last-1)//128-1)*128+1)
        if not snapshot["end"] or [row[0] for row in snapshot["rows"]] != list(range(first, last+1)):
            errors.append("incomplete ordered snapshot")
    if len(snapshots) != 3:
        errors.append("three requests did not produce three snapshots")
    result = {"state": "failed" if errors else "verified", "errors": errors,
              "snapshots": snapshots, "command_bytes_hex": b"log\nlog\nlog\n".hex(),
              "host_elapsed_s": time.monotonic()-started,
              "raw_sha256": hashlib.sha256((a.out/"uart.raw").read_bytes()).hexdigest()}
    (a.out/"log-burst.result.json").write_text(json.dumps(result, indent=2)+"\n")
    print(json.dumps({"state": result["state"], "errors": errors,
                      "snapshots": [{"last": s["last"], "rows": len(s["rows"]), "end": s["end"]} for s in snapshots]}))


if __name__ == "__main__":
    main()
