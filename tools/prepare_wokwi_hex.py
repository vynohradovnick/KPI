#!/usr/bin/env python3
"""Preserve program HEX and explicitly seed the two journal pages as erased."""
import argparse
from pathlib import Path


def erased_journal(source):
    lines = source.splitlines()
    if not lines or lines[-1] != ":00000001FF":
        raise ValueError("Expected one final Intel HEX EOF record")
    base = 0
    for i, line in enumerate(lines):
        if not line.startswith(":"):
            raise ValueError("Invalid Intel HEX record")
        data = bytes.fromhex(line[1:])
        if len(data) != data[0] + 5 or sum(data) & 255:
            raise ValueError("Invalid Intel HEX length or checksum")
        address = int.from_bytes(data[1:3], "big")
        kind = data[3]
        if kind == 1 and i != len(lines) - 1:
            raise ValueError("Premature Intel HEX EOF")
        if kind == 4:
            base = int.from_bytes(data[4:-1], "big") << 16
        elif kind == 2:
            base = int.from_bytes(data[4:-1], "big") << 4
        elif kind == 0 and base + address < 0x08008000 and base + address + data[0] > 0x08007000:
            raise ValueError("Source already contains journal bytes; retain that image separately")

    def record(address, kind, payload):
        data = bytes([len(payload), address >> 8, address & 255, kind]) + payload
        return ":" + data.hex().upper() + f"{(-sum(data)) & 255:02X}"

    result = lines[:-1] + [record(0, 4, b"\x08\x00")]
    result += [record(address, 0, b"\xff" * 16) for address in range(0x7000, 0x8000, 16)]
    return "\n".join(result + [":00000001FF"]) + "\n"


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("source", type=Path)
    parser.add_argument("destination", type=Path)
    args = parser.parse_args()
    content = erased_journal(args.source.read_text())
    if args.destination.exists() and args.destination.read_text() != content:
        raise SystemExit("Destination differs; preserve the previous image before generating a new one")
    args.destination.write_text(content)


if __name__ == "__main__":
    main()
