#include "product.h"
#include "main.h"
#include <stdio.h>
/* Hooks run within the kernel queue critical section, before the count changes.
 * live_peak includes the RTC event already removed from its queue. */
static struct {uint16_t queue_peak,live_peak;uint8_t in_rtc;} stat[5];
static QActive *actor(unsigned id) {
    switch(id) {case 0:return AO_Cue;case 1:return AO_Light;case 2:return AO_Imu;
    case 3:return AO_Console;default:return AO_Journal;}
}
void stage_queue_trace(void *queue,unsigned action) {
    for(unsigned id=0;id<5;++id)if(actor(id)->eQueue==queue) {
        unsigned queued=(unsigned)uxQueueMessagesWaitingFromISR(queue);
        if(action==1) {
            ++queued;
            if(queued>stat[id].queue_peak)stat[id].queue_peak=(uint16_t)queued;
            unsigned const live=queued+stat[id].in_rtc;
            if(live>stat[id].live_peak)stat[id].live_peak=(uint16_t)live;
        } else if(action==2)stat[id].in_rtc=1;
        else stat[id].in_rtc=0;
        break;
    }
}
size_t BSP_qstat(char *dst,size_t capacity) {
    static char const * const names[]={"cue","light","imu","console","journal"};
    static unsigned const lengths[]={12,4,6,12,6};
    size_t used=0;
    for(unsigned id=0;id<5;++id) {
        unsigned current,peak,live;
        taskENTER_CRITICAL();current=(unsigned)uxQueueMessagesWaitingFromISR(actor(id)->eQueue);
        peak=stat[id].queue_peak;live=stat[id].live_peak;taskEXIT_CRITICAL();
        int const written=snprintf(dst+used,capacity-used,"QSTAT ao=%s used=%u capacity=%u peak=%u live_peak=%u\r\n",names[id],current,lengths[id],peak,live);
        if(written<0 || (size_t)written>=capacity-used)return used;
        used+=(size_t)written;
    }
    extern uint32_t _estack,_Min_Stack_Size;
    uint32_t *paint=(uint32_t *)((uintptr_t)&_estack-(uintptr_t)&_Min_Stack_Size);
    for(unsigned budget=0;budget<(uintptr_t)&_Min_Stack_Size/4U && *paint==0xdeadbeefU;++budget)++paint;
    int const written=snprintf(dst+used,capacity-used,"POOL small_min=%u payload_min=%u line_min=%u sample_MCUms=%lu\r\nHEAP free=0 min_ever_free=0 total=0 static=1 msp_used=%u\r\n",
        (unsigned)QF_getPoolMin(1U),(unsigned)QF_getPoolMin(2U),(unsigned)QF_getPoolMin(3U),(unsigned long)BSP_now(),
        (unsigned)((uintptr_t)&_estack-(uintptr_t)paint));
    return written>0 && (size_t)written<capacity-used?used+(size_t)written:used;
}
