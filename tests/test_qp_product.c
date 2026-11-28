#include "product.h"
#include "bus_irq.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Manual priority dispatch of the real QEP/QF machines; no RTOS timing claim. */
static uint32_t now,adc_due,tx_at=UINT32_MAX,qualified;
static bool led,mount,pir,tilt,dim,adc_pending,tx_requested;
static bool journal_mark,log_mark;
static unsigned journal_brackets,log_brackets;
static uint32_t led_started,starts,early_timeouts;
static char output[250000];static size_t output_used;
static struct {bool active,reading;uint8_t address,reg,length;uint32_t generation,due;} bus;
static StageBusInfo bus_info;
static StageRecord flash[JOURNAL_SLOT_COUNT];static uint32_t flash_ready;
static unsigned completed_programs;
bool BSP_pir(void) {return pir;}
void BSP_led(bool on) {if(on && !led){led_started=now;++starts;}led=on;}
void BSP_mount(bool on) {mount=on;}
void BSP_journal_mark(bool on) {
    assert(on!=journal_mark);journal_mark=on;if(on)++journal_brackets;
}
void BSP_log_mark(bool on) {if(on && !log_mark)++log_brackets;log_mark=on;}
void BSP_reset(void) {assert(!"Reset not requested by host scenario");}
uint32_t BSP_rx_drops(void) {return 0;}
uint16_t BSP_us(void) {return (uint16_t)(now*1000U);}
uint32_t BSP_now(void) {return now;}
void BSP_work(unsigned code) {
    static bool active;
    if(code){assert(!active);active=true;}else {assert(active);active=false;}
}
void BSP_confirm(void) {++qualified;}
bool BSP_adc_start(void) {assert(!adc_pending);adc_pending=true;adc_due=now+1;return true;}
void BSP_adc_abort(void) {adc_pending=false;}
void BSP_tx_request(void) {tx_requested=true;}
bool BSP_tx_byte(uint8_t byte) {
    if(tx_at==now)return false;
    tx_at=now;assert(output_used+1<sizeof(output));output[output_used++]=(char)byte;return true;
}
size_t BSP_tasks(char *dst,size_t capacity) {
    char const *names[]={"cue","light","imu","console","journal","IDLE"};size_t used=0;
    for(unsigned i=0;i<6;++i)used+=(size_t)snprintf(dst+used,capacity-used,
        "OS task=%s runtime_ms=1234567 total_ms=2345678 free_min_words=123 prio=%u\r\n",names[i],i);
    return used;
}
size_t BSP_qstat(char *dst,size_t capacity) {
    char const *names[]={"cue","light","imu","console","journal"};size_t used=0;
    for(unsigned i=0;i<5;++i)used+=(size_t)snprintf(dst+used,capacity-used,
        "QSTAT ao=%s used=12 capacity=12 peak=12 live_peak=13\r\n",names[i]);
    used+=(size_t)snprintf(dst+used,capacity-used,"HEAP free=0 min_ever_free=0 total=0 static=1 msp_used=200\r\n");return used;
}
bool BSP_bus_start(uint32_t generation,uint8_t address,uint8_t reg,bool reading,uint8_t value,uint8_t length) {
    assert(!bus.active);assert(reading || value==1);
    bus.active=true;bus.generation=generation;bus.address=address;bus.reg=reg;
    bus.reading=reading;bus.length=length;bus.due=now+1;++bus_info.started;return true;
}
void BSP_bus_abort(void) {bus.active=false;}
StageBusInfo BSP_bus_info(void) {return bus_info;}
static StageRecord read_slot(void *context,unsigned slot) {(void)context;return flash[slot];}
static bool erase_page(void *context,unsigned page) {
    (void)context;memset(flash+page*JOURNAL_SLOTS_PER_PAGE,0xff,JOURNAL_SLOTS_PER_PAGE*sizeof(StageRecord));
    flash_ready=now+2;return true;
}
static bool program_half(void *context,unsigned slot,unsigned half,uint32_t low,uint32_t high) {
    (void)context;uint32_t *words=(uint32_t *)&flash[slot];
    words[2*half]&=low;words[2*half+1]&=high;flash_ready=now+2;++completed_programs;return true;
}
static enum JournalPoll poll_flash(void *context) {(void)context;return now<flash_ready?JOURNAL_IO_BUSY:JOURNAL_IO_READY;}
static void finish_flash(void *context) {(void)context;}
JournalIO const *BSP_journal_io(void) {
    static JournalIO const io={NULL,read_slot,erase_page,program_half,poll_flash,finish_flash};return &io;
}
void QF_onStartup(void) {}void QF_onCleanup(void) {}void QF_onClockTick(void) {}
Q_NORETURN Q_onError(char const *module,int_t id) {
    fprintf(stderr,"QP assertion %s:%d at %u ms\n",module,id,now);abort();
}
static void pump(void) {
    QActive *ordered[]={AO_Cue,AO_Light,AO_Imu,AO_Console,AO_Journal};
    for(unsigned guard=0;guard<128;++guard) {
        QActive *ready=NULL;
        for(unsigned i=0;i<Q_DIM(ordered);++i)if(ordered[i]->eQueue.frontEvt.e) {ready=ordered[i];break;}
        if(!ready)return;
        QEvt const *event=QActive_get_(ready);QASM_DISPATCH(ready,event,ready->prio);QF_gc(event);
    }
    assert(!"Unbounded RTC event chain");
}
static void command(char const *text) {
    LineEvt *line=Q_NEW(LineEvt,CONSOLE_LINE_SIG);assert(strlen(text)<sizeof(line->text));
    strcpy(line->text,text);QACTIVE_POST(AO_Console,&line->super,NULL);
}
static void edge(bool high) {
    if(pir==high)return;pir=high;
    PirEvt *event=Q_NEW(PirEvt,PIR_EDGE_SIG);event->high=high;event->time_ms=now;
    QACTIVE_POST(AO_Cue,&event->super,NULL);
}
static void fake_interrupts(void) {
    static QEvt const tx_ready=QEVT_INITIALIZER(CONSOLE_TX_SIG);
    if(tx_requested) {
        tx_requested=false;
        QACTIVE_POST(AO_Console,&tx_ready,NULL);
    }
    if(adc_pending && now>=adc_due) {
        adc_pending=false;SampleEvt *event=Q_NEW(SampleEvt,ADC_DONE_SIG);
        event->time_ms=now;event->raw=dim?2000:1300;QACTIVE_POST(AO_Light,&event->super,NULL);
    }
    if(bus.active && now>=bus.due) {
        bus.active=false;BusEvt *event=Q_NEW(BusEvt,BUS_DONE_SIG);
        event->generation=bus.generation;event->error=bus.address==0x68?0:1;
        event->length=bus.reading?bus.length:0;memset(event->bytes,0,sizeof(event->bytes));
        if(bus.reg==0x75)event->bytes[0]=0x68;
        else if(bus.reg==0x3b) {
            event->bytes[4]=0x40;
            if(tilt){event->bytes[0]=0x26;event->bytes[1]=0x66;}
        }
        QACTIVE_POST(AO_Imu,&event->super,NULL);
    }
}
int main(void) {
    AppMetric wrapped={0};now=100;uint16_t const short_start=BSP_us();
    Product_metric_begin(&wrapped,10);now=170;Product_metric_end(&wrapped,short_start);
    assert(wrapped.invalid==1 && wrapped.work_sum==0);
    now=180;Product_metric_begin(&wrapped,10);uint16_t const valid_start=BSP_us();
    now=181;Product_metric_end(&wrapped,valid_start);
    assert(wrapped.work_min==1000 && wrapped.work_max==1000 && wrapped.invalid==1);now=0;
    static QEvtPtr cue_queue[12],light_queue[4],imu_queue[6],console_queue[12],journal_queue[6];
    static QF_MPOOL_EL(SampleEvt) samples[8];static QF_MPOOL_EL(ImuEvt) payloads[8];
    static QF_MPOOL_EL(LineEvt) lines[4];
    memset(flash,0xff,sizeof(flash));QF_init();QF_poolInit(samples,sizeof(samples),sizeof(samples[0]));
    QF_poolInit(payloads,sizeof(payloads),sizeof(payloads[0]));
    QF_poolInit(lines,sizeof(lines),sizeof(lines[0]));Stage_ctor();
    QActive_start(AO_Journal,1,journal_queue,Q_DIM(journal_queue),NULL,0,NULL);
    QActive_start(AO_Console,2,console_queue,Q_DIM(console_queue),NULL,0,NULL);
    QActive_start(AO_Imu,3,imu_queue,Q_DIM(imu_queue),NULL,0,NULL);
    QActive_start(AO_Light,4,light_queue,Q_DIM(light_queue),NULL,0,NULL);
    QActive_start(AO_Cue,5,cue_queue,Q_DIM(cue_queue),NULL,0,NULL);
    static QEvt const boot=QEVT_INITIALIZER(CONSOLE_BOOT_SIG);QACTIVE_POST(AO_Console,&boot,NULL);
    unsigned long_fronts=0;
    for(now=0;now<1240000;++now) {
        switch(now) {
        case 1000:case 3000:case 6100:case 9000:edge(true);break;
        case 1040:case 3500:case 6200:case 9100:edge(false);break;
        case 4000:dim=true;break;
        case 5000:tilt=true;break;
        case 6000:command("move on");break;
        case 6500:command("move off");break;
        case 8000:tilt=false;dim=false;break;
        case 10000:command("i2c fault");break;
        case 10500:command("status");break;
        case 11500:command("i2c restore");break;
        case 12500:command("status");break;
        case 13000:command("log");break;
        case 15000:command("__overlong__");break;
        case 15100:command("invalid");break;
        case 16000:command("status");break;
        case 26000:command("metrics");break;
        case 26001:command("tasks");break;
        case 26002:command("heap");break;
        case 26003:command("log");break;
        case 1230000:command("log");break;
        }
        if(now>=40000) {
            uint32_t const phase=(now-40000)%40000;
            if(phase==0){assert(!led);edge(true);++long_fronts;}
            if(phase==100)edge(false);
            if(phase==40){assert(led);assert(led_started<=now && now-led_started<=40);}
            if(phase==15100)assert(!led);
        }
        fake_interrupts();QTIMEEVT_TICK_X(0,NULL);pump();
        /* Timeout before the absolute deadline must not cancel a live transfer. */
        if(bus.active && now+1==bus.due) {
            static QEvt const early=QEVT_INITIALIZER(BUS_TIMEOUT_SIG);
            QACTIVE_POST(AO_Imu,&early,NULL);pump();++early_timeouts;
            BusEvt *late=Q_NEW(BusEvt,BUS_DONE_SIG);
            late->generation=bus.generation-1U;late->error=1;late->length=0;
            QACTIVE_POST(AO_Imu,&late->super,NULL);pump();
        }
        if(now==1040)assert(led);
        if(now==5050)assert(mount);
        if(now==6010 || now==6200 || now==7900)assert(!led && !mount);
        if(now==8100)assert(!led && !mount);
        if(now==9040)assert(led);
        if(now==24100)assert(!led);
    }
    printf("HOST_UART_BEGIN\n%s\nHOST_UART_END\n",output);
    assert(long_fronts==30 && qualified==33 && early_timeouts>50000);
    assert(strstr(output,"mode=show") && strstr(output,"imu=stale") && strstr(output,"imu=ok"));
    assert(strstr(output,"OK settling") && strstr(output,"ERR line") && strstr(output,"ERR command"));
    assert(strstr(output,"log begin last=") && strstr(output,"log n=") && strstr(output,"log end"));
    assert(strstr(output,"log begin last=68"));
    assert(strstr(output,"task=pir") && strstr(output,"task=ldr") && strstr(output,"task=imu"));
    assert(strstr(output,"QSTAT ao=journal") && strstr(output,"HEAP free=0 min_ever_free=0 total=0 static=1 msp_used=200"));
    unsigned valid=0;bool events[7]={false};
    for(unsigned i=0;i<JOURNAL_SLOT_COUNT;++i)if(journal_record_valid(&flash[i])) {++valid;events[flash[i].event]=true;}
    for(unsigned event=STAGE_SHOW;event<=STAGE_IMU_BACK;++event)assert(events[event]);
    assert(valid>=67 && completed_programs==2*valid);
    assert(journal_brackets==valid && log_brackets==3 && !journal_mark && !log_mark);
    printf("PASS real five-AO QEP/QF:1240000synthetic_ms,30WAIT_SHOWfronts,33qualified,move/settling/mount/fault/recovery/log/UART; records=%u programs=%u early_timeouts_and_stale_DONE=%u\n",valid,completed_programs,early_timeouts);
}
