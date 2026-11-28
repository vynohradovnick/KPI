#include "app.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static uint32_t now, qualified[110], qualified_count, cue_steps, adc_starts;
static bool pir, led;
static char output[18000];
static size_t output_used;
bool BSP_pir(void) { return pir; }
void BSP_led(bool on) { led=on; }
uint32_t BSP_now(void) { return now; }
void BSP_work(unsigned code) { assert(code==1); ++cue_steps; }
void BSP_confirm(void) { assert(qualified_count<110); qualified[qualified_count++]=now; }
bool BSP_adc_start(void) {
    ++adc_starts;
    SampleEvt *sample=Q_NEW(SampleEvt,ADC_DONE_SIG);
    sample->time_ms=now; sample->raw=1410;
    QACTIVE_POST(AO_Light,&sample->super,NULL);
    return true;
}
void BSP_adc_abort(void) { assert(!"Unexpected ADC timeout"); }
bool BSP_tx_byte(uint8_t byte) {
    assert(output_used+1<sizeof(output));output[output_used++]=(char)byte;return true;
}
size_t BSP_tasks(char *dst,size_t capacity) {
    return (size_t)snprintf(dst,capacity,"HOST QEP/QF dispatch harness; not FreeRTOS runtime\r\n");
}
void QF_onStartup(void) { }
void QF_onCleanup(void) { }
void QF_onClockTick(void) { }
Q_NORETURN Q_onError(char const *module,int_t id) {
    fprintf(stderr,"QP assertion %s:%d at %u ms\n",module,id,now);abort();
}
static void pump(void) {
    QActive *ordered[]={AO_Cue,AO_Light,AO_Console};
    for(unsigned guard=0;guard<64;++guard) {
        QActive *ready=NULL;
        for(unsigned i=0;i<3;++i) {
            /* A lower-priority UART owner can be delayed by a long operation. */
            if(ordered[i]==AO_Console && now>=2020 && now<2060)continue;
            if(ordered[i]->eQueue.frontEvt.e) { ready=ordered[i];break; }
        }
        if(!ready)return;
        QEvt const *event=QActive_get_(ready);
        QASM_DISPATCH(ready,event,ready->prio);QF_gc(event);
    }
    assert(!"Unbounded RTC event chain");
}
int main(void) {
    static QEvtPtr cue_queue[12],light_queue[4],console_queue[12];
    static QF_MPOOL_EL(SampleEvt) samples[16];
    static QF_MPOOL_EL(LineEvt) lines[4];
    QF_init();QF_poolInit(samples,sizeof(samples),sizeof(samples[0]));
    QF_poolInit(lines,sizeof(lines),sizeof(lines[0]));Stage_ctor();
    QActive_start(AO_Console,1,console_queue,Q_DIM(console_queue),NULL,0,NULL);
    QActive_start(AO_Light,3,light_queue,Q_DIM(light_queue),NULL,0,NULL);
    QActive_start(AO_Cue,4,cue_queue,Q_DIM(cue_queue),NULL,0,NULL);
    /* 100 long fronts exercise the actual hierarchy, timers and pool recycling. */
    for(now=0;now<415000;++now) {
        bool const raw=now<400000 && now%4000>=2000;
        if(raw!=pir) {
            pir=raw;PirEvt *edge=Q_NEW(PirEvt,PIR_EDGE_SIG);edge->high=raw;edge->time_ms=now;
            QACTIVE_POST(AO_Cue,&edge->super,NULL);
        }
        QTIMEEVT_TICK_X(0,NULL);pump();
        if(now==400000)assert(led);
    }
    assert(qualified_count==100 && !led);
    for(unsigned i=0;i<100;++i) {
        uint32_t const front=2000+4000*i;
        assert(qualified[i]>=front+10 && qualified[i]<=front+20);
    }
    assert(cue_steps==41500 && adc_starts==8300);
    assert(strstr(output,"n=100 ") && strstr(output,"adc=1410 med=1410 dim=0"));
    printf("QP real HSM/QTimeEvt:100fronts/41500Cue/8300ADC,renewal,15s expiry,pool recycling passed\n");
}
