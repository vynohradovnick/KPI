#!/usr/bin/env python3
"""Analyze controlled stimulus/output timing from native VCD, including suppressed modes."""
import argparse
from bisect import bisect_right
import hashlib
import json
from pathlib import Path
import re
from statistics import median

from analyze_stage import read_vcd, ranges, stats, uart_lines


def level(edges, stamp):
    index=bisect_right([t for t,v in edges],stamp)-1
    return edges[index][1] if index>=0 else 0


def constant(edges, start, end, value):
    return level(edges,start)==value and not any(start<t<end and v!=value for t,v in edges)


def main():
    parser=argparse.ArgumentParser()
    parser.add_argument("vcd",type=Path)
    parser.add_argument("--out",type=Path,required=True)
    parser.add_argument("--kind",choices=["basic","bounds"],default="basic")
    parser.add_argument("--end-ms",type=int,default=150000)
    parser.add_argument("--mount-channel",default="D2")
    parser.add_argument("--stim-channel",default="D3")
    parser.add_argument("--uart-channel",default="D1")
    parser.add_argument("--main-vcd",type=Path)
    parser.add_argument("--uart",type=Path)
    args=parser.parse_args()
    edges,capture_end=read_vcd(args.vcd)
    main_edges,main_end=read_vcd(args.main_vcd) if args.main_vcd else (edges,capture_end)
    end=min(capture_end,main_end,args.end_ms*1_000_000)
    decoded=[(None,line) for line in args.uart.read_text(errors="replace").splitlines()] if args.uart else list(uart_lines(edges[args.uart_channel],capture_end))
    events=[]
    for stamp,text in decoded:
        match=re.fullmatch(r"event=(\d+) t_ms=(\d+) stored=(\d+)",text)
        if match: events.append({"kind":int(match[1]),"mcu_ms":int(match[2]),"stored":int(match[3]),"UART_end_ns":stamp})
    led=main_edges["D0"];pir=main_edges["D4"]
    led_rises=[t for t,v in led if v]
    offsets=[]
    for event in events:
        if event["kind"]==1 and event["mcu_ms"]*1_000_000<end:
            candidate=min(led_rises,key=lambda t:abs(t-event["mcu_ms"]*1_000_000))
            if abs(candidate-event["mcu_ms"]*1_000_000)<200_000_000:
                offsets.append(candidate-event["mcu_ms"]*1_000_000)
    offset=median(offsets) if offsets else None
    mode_events=sorted((event["mcu_ms"]*1_000_000+offset,event["kind"]) for event in events
                       if offset is not None and event["kind"] in [1,2,3,5,6])
    def context(stamp):
        mode=2;fault=False
        for when,kind in mode_events:
            if when>stamp:break
            if kind in [1,2,3]:mode=kind
            else:fault=kind==5
        near=any(abs(when-stamp)<50_000_000 for when,kind in mode_events if kind in [1,2,3])
        return mode,fault,near
    mount=edges[args.mount_channel];stim=edges[args.stim_channel]
    mount_rises=[t for t,v in mount if v]
    pairs=[]
    for stamp,value in stim:
        if not value or stamp>end:continue
        mode,fault,near=context(stamp)
        blocked=mode==3 or fault
        index=bisect_right(mount_rises,stamp)
        response=mount_rises[index] if index<len(mount_rises) and mount_rises[index]<=min(stamp+500_000_000,end) else None
        pairs.append({"stim_ns":stamp,"mount_ns":response,"suppressed_mode":blocked,
                      "mode_at_onset":{1:"show",2:"wait",3:"move/settling"}[mode],
                      "IMU_unavailable":fault,"near_mode_transition_exclude_mode_count":near,
                      "latency_ms":(response-stamp)/1_000_000 if response is not None else None})
    eligible=[row for row in pairs if not row["suppressed_mode"]]
    result={"capture_sha256":hashlib.sha256(args.vcd.read_bytes()).hexdigest(),"capture_end_ns":capture_end,
            "analysis_source_sha256":hashlib.sha256(Path(__file__).read_bytes()).hexdigest(),
            "raw_sha256":hashlib.sha256(args.uart.read_bytes()).hexdigest() if args.uart else None,
            "main_capture_sha256":hashlib.sha256(args.main_vcd.read_bytes()).hexdigest() if args.main_vcd else None,
            "analysis_end_ns":end,"kind":args.kind,"mount_pairs":pairs,
            "mount_latency_ms":stats([row["latency_ms"] for row in eligible if row["latency_ms"] is not None]),
            "missing_eligible_mount":sum(row["mount_ns"] is None for row in eligible),
            "unexpected_mount_during_suppressed_stimulus":sum(row["mount_ns"] is not None for row in pairs if row["suppressed_mode"]),
            "MCU_to_VCD_offset_ns":offset,"offset_observations_ns":offsets,
            "offset_scope":"mode eligibility only; latency uses independent stimulus/output pins; state timestamps may precede application by IMU read time",
            "events":events}
    result["mount_latency_by_mode_ms"]={mode:stats([row["latency_ms"] for row in eligible
        if row["mode_at_onset"]==mode and not row["near_mode_transition_exclude_mode_count"] and row["latency_ms"] is not None])
        for mode in ["wait","show"]}
    if args.kind=="basic":
        samples=main_edges.get("D7",[])
        long_pir=[(a,b) for a,b in ranges(pir) if b-a>=20_000_000]
        qualifications=[]
        for a,b in long_pir:
            reads=[t for t,v in samples if v and a<t<b]
            if len(reads)>=2:qualifications.append(reads[1])
        expected_end=qualifications[-1]+15_000_000_000 if qualifications else None
        falls=[t for t,v in led if not v and t>20_000_000_000]
        observed_end=min(falls,key=lambda t:abs(t-expected_end)) if expected_end is not None and falls else None
        adc=[t for t,v in main_edges.get("D5",[]) if v]
        result["basic"]={"short_PIR_ignored":not any(500_000_000<t<4_500_000_000 for t in led_rises),
            "qualified_PIR_sample2_ns":qualifications,"expected_end_from_last_sample_ns":expected_end,
            "observed_LED_end_ns":observed_end,
            "end_minus_last_qualification_ms":(observed_end-qualifications[-1])/1_000_000 if observed_end is not None else None,
            "held_high_does_not_extend":constant(led,27_100_000_000,35_000_000_000,0),
            "spike_ADC_reads_ns":[t for t in adc if 14_000_000_000<=t<14_050_000_000],
            "spike_LED_remains_on":constant(led,13_000_000_000,15_000_000_000,1),
            "hysteresis_dim_halfperiod_ms":stats([(b-a)/1_000_000 for a,b in ranges(led) if 10_500_000_000<a<b<11_800_000_000]),
            "bright_recovery_steady":constant(led,12_500_000_000,15_000_000_000,1),
            "bright_recovery_and_mount_overlap":constant(led,13_200_000_000,13_800_000_000,1) and constant(mount,13_200_000_000,13_800_000_000,1),
            "ADC_period_ms":stats([(b-a)/1_000_000 for a,b in zip(adc,adc[1:]) if b<=end])}
    else:
        first_bad=next(t for t,v in stim if v)
        fixture_offset=first_bad-1_000_000_000
        safe=[]
        for index in range(int((end-fixture_offset)//4_000_000_000)):
            if index%2==0:continue
            start=fixture_offset+index*4_000_000_000+1_100_000_000
            finish=fixture_offset+index*4_000_000_000+2_000_000_000
            safe.append({"case":index%24,"start_ns":start,"end_ns":finish,
                         "mount_remains_off":constant(mount,start,finish,0)})
        result["safe_threshold_windows"]=safe
        blocked_windows=[]
        for index,(start,kind) in enumerate(mode_events):
            if kind!=3 or start>end:continue
            finish=next((stamp for stamp,following in mode_events[index+1:] if following==2),end)
            a,b=start+50_000_000,min(finish-50_000_000,end)
            if b<=a:continue
            pir_count=sum(a<t<b and value for t,value in pir)
            blocked_windows.append({"start_ns":a,"end_ns":b,"PIR_rises":pir_count,
                "LED_remains_off":constant(led,a,b,0),"mount_remains_off":constant(mount,a,b,0)})
        result["move_and_settling_windows"]=blocked_windows
        acks=[stamp for stamp,text in decoded if text=="OK settling" and stamp is not None and stamp<end]
        waits=[stamp for stamp,kind in mode_events if kind==2]
        lows=[stamp for stamp,value in stim if not value]
        settling=[]
        for ack in acks:
            wait=next((stamp for stamp in waits if stamp>ack),None)
            if wait is None:continue
            stable=max([stamp for stamp in lows if stamp<=wait],default=0)
            settling.append({"off_ack_ns":ack,"wait_state_stamp_ns":wait,"last_bad_fall_ns":stable,
                "after_later_of_off_ack_and_stable_ms":(wait-max(stable,ack))/1_000_000})
        result["settling_observations"]=settling
    args.out.write_text(json.dumps(result,indent=2)+"\n")
    print(json.dumps({k:v for k,v in result.items() if k not in ["mount_pairs","events","offset_observations_ns","safe_threshold_windows"]},indent=2))


if __name__=="__main__":main()
