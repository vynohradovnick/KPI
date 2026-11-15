#!/usr/bin/env python3
"""Sequential UART check after the ordinary collector exits; deliberate reset, not S2."""
import argparse
import hashlib
import json
from pathlib import Path
import re
import time

import serial
from collect_stage import save


def validate_snapshots(before,after):
    if not before or not after or before["last"]<=0 or after["last"]<before["last"]:return False
    for snapshot in [before,after]:
        last=snapshot["last"];first=max(1,((last-1)//128-1)*128+1)
        if [row[0] for row in snapshot["records"]]!=list(range(first,last+1)):return False
    old={number:(stamp,event) for number,stamp,event in before["records"]}
    new={number:(stamp,event) for number,stamp,event in after["records"]}
    return bool(old) and all(new.get(number)==record for number,record in old.items())


def main():
    parser=argparse.ArgumentParser()
    parser.add_argument("--port",type=int,required=True)
    parser.add_argument("--out",type=Path,required=True)
    parser.add_argument("--elf",type=Path,required=True)
    args=parser.parse_args()
    args.out.mkdir(parents=True,exist_ok=False)
    phases=[];commands=[];buffer=bytearray()
    begun=time.monotonic();state="failed";detail=""
    before=after=None;boot=None;initial_status=None
    try:
        with serial.serial_for_url(f"rfc2217://127.0.0.1:{args.port}",115200,timeout=.01) as uart, \
                (args.out/"uart.raw").open("wb",buffering=0) as raw:
            def send(command):
                uart.write((command+"\n").encode());commands.append({"command":command,"host_elapsed_s":time.monotonic()-begun})
            def read_until(predicate,limit=20):
                end=time.monotonic()+limit;lines=[]
                while time.monotonic()<end:
                    chunk=uart.read(8192)
                    if chunk:raw.write(chunk);buffer.extend(chunk)
                    while b"\n" in buffer:
                        line,_,rest=buffer.partition(b"\n");buffer[:]=rest;text=line.decode(errors="replace").strip();lines.append(text)
                        if predicate(text):phases.append(lines);return lines
                phases.append(lines);raise TimeoutError("bounded UART response not observed")
            def snapshot():
                send("log");lines=read_until(lambda text:text=="log end")
                header=next(re.fullmatch(r"log begin last=(\d+)",line) for line in lines if line.startswith("log begin last="))
                records=[tuple(map(int,m.groups())) for line in lines if (m:=re.fullmatch(r"log n=(\d+) t_ms=(\d+) event=(\d+)",line))]
                return {"last":int(header[1]),"records":records}
            send("status");lines=read_until(lambda text:text.startswith("t_ms="));initial_status=next(line for line in lines if line.startswith("t_ms="))
            before=snapshot();send("reset");lines=read_until(lambda text:"StageCue lab" in text);boot=next(line for line in lines if "StageCue lab" in line)
            send("status");read_until(lambda text:text.startswith("t_ms="));after=snapshot()
            state="verified" if validate_snapshots(before,after) else "failed"
    except Exception as exc:detail=str(exc)
    raw=args.out/"uart.raw"
    save(args.out/"reset.result.json",{"state":state,"detail":detail,"scope":"intentional UART reset with retained model flash; not continuous S2",
        "initial_status":initial_status,"post_reset_boot":boot,"before":before,"after":after,
        "commands":commands,"phases":phases,"elf_sha256":hashlib.sha256(args.elf.read_bytes()).hexdigest(),
        "raw_sha256":hashlib.sha256(raw.read_bytes()).hexdigest() if raw.exists() else None})
    return 0 if state=="verified" else 1


if __name__=="__main__":raise SystemExit(main())
