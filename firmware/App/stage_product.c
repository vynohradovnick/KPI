#include "app.h"
#include "product.h"
#include "stage_inputs.h"
#include <stdio.h>
#include <string.h>
Q_DEFINE_THIS_MODULE("stage_qp")

typedef struct {
    QActive super;
    QTimeEvt tick, end;
    StageMotion motion;
    uint32_t show_ms, end_ms, sequence,log_errors;
    AppMetric metric;
    int32_t accel[3];
    uint16_t raw, median;
    uint8_t mode,streak;
    bool dim, raw_pir,mount,ready,imu_seen;
} Cue;
typedef struct {
    QActive super;
    QTimeEvt tick, timeout;
    StageLight filter;
    uint32_t samples, timeouts,started,deadline;
    AppMetric metric;
} Light;
typedef struct {
    QActive super;
    QTimeEvt report;
    char bytes[1024];
    uint16_t head, tail, used;
    uint32_t lost;
    bool tx_active;
    uint32_t cookie,log_cursor,log_stop,log_cookie;
    bool log_active,log_waiting;
    QEQueue commands;QEvtPtr command_storage[4];
} Console;
static Cue cue;
static Light light;
static Console console;
QActive * const AO_Cue = &cue.super;
QActive * const AO_Light = &light.super;
QActive * const AO_Console = &console.super;
static QState Cue_initial(Cue *me, void const *par);
static QState Cue_active(Cue *me, QEvt const *e);
static QState Cue_wait(Cue *me, QEvt const *e);
static QState Cue_show(Cue *me, QEvt const *e);
static QState Cue_operational(Cue *me,QEvt const *e);
static QState Cue_move(Cue *me,QEvt const *e);
static QState Cue_settling(Cue *me,QEvt const *e);
static QState Light_initial(Light *me, void const *par);
static QState Light_wait(Light *me, QEvt const *e);
static QState Light_converting(Light *me, QEvt const *e);
static QState Console_initial(Console *me, void const *par);
static QState Console_ready(Console *me, QEvt const *e);
static QState Console_idle(Console *me, QEvt const *e);
static QState Console_draining(Console *me, QEvt const *e);
static QEvt const confirmed = QEVT_INITIALIZER(PIR_CONFIRMED_SIG);

void Stage_ctor(void) {
    Journal_ctor();
#ifdef STAGE_QP_IMU
    Imu_ctor();
#endif
    QActive_ctor(AO_Cue, Q_STATE_CAST(&Cue_initial));
    QTimeEvt_ctorX(&cue.tick, AO_Cue, CUE_TICK_SIG, 0U);
    QTimeEvt_ctorX(&cue.end, AO_Cue, SHOW_END_SIG, 0U);
    QActive_ctor(AO_Light, Q_STATE_CAST(&Light_initial));
    QTimeEvt_ctorX(&light.tick, AO_Light, ADC_TICK_SIG, 0U);
    QTimeEvt_ctorX(&light.timeout, AO_Light, ADC_TIMEOUT_SIG, 0U);
    QActive_ctor(AO_Console, Q_STATE_CAST(&Console_initial));
    QEQueue_init(&console.commands,console.command_storage,Q_DIM(console.command_storage));
    QTimeEvt_ctorX(&console.report,AO_Console,CONSOLE_REPORT_SIG,0U);
}
static void Cue_record(Cue *me,enum StageEvent value) {
    JournalEvt *event=Q_NEW_X(JournalEvt,1U,JOURNAL_REQUEST_SIG);
    if(!event) {++me->log_errors;return;}
    event->cookie=0;event->operation=JOURNAL_APPEND;
    event->time_ms=BSP_now();event->event=(uint8_t)value;event->number=0;
    if(!QACTIVE_POST_X(AO_Journal,&event->super,1U,&me->super))++me->log_errors;
}
static void Cue_reply(Cue *me,uint32_t cookie,bool accepted) {
    StatusEvt *reply=Q_NEW(StatusEvt,PRODUCT_REPLY_SIG);
    reply->time_ms=BSP_now();reply->log_errors=me->log_errors;reply->cookie=cookie;
    memcpy(reply->accel,me->accel,sizeof(reply->accel));
    reply->raw=me->raw;reply->median=me->median;reply->mode=me->mode;
    reply->pir=me->motion.level;reply->dim=me->dim;reply->mount=me->mount;
    reply->ready=me->ready;reply->accepted=accepted;
    QACTIVE_POST(AO_Console,&reply->super,&me->super);
}
static bool unstable(ImuEvt const *sample) {
    return sample->accel[0]>258 || sample->accel[0]<-258 ||
        sample->accel[1]>258 || sample->accel[1]<-258 ||
        sample->accel[2]<850 || sample->accel[2]>1150 ||
        sample->gyro[0]>40000 || sample->gyro[0]<-40000 ||
        sample->gyro[1]>40000 || sample->gyro[1]<-40000 ||
        sample->gyro[2]>40000 || sample->gyro[2]<-40000;
}
static bool Cue_imu(Cue *me,ImuEvt const *sample) {
    if(!sample->ready && (!me->imu_seen || me->ready))Cue_record(me,STAGE_IMU_LOST);
    if(sample->ready && me->imu_seen && !me->ready)Cue_record(me,STAGE_IMU_BACK);
    me->imu_seen=true;me->ready=sample->ready;
    memcpy(me->accel,sample->accel,sizeof(me->accel));
    if(!me->ready) {me->mount=false;me->streak=0;BSP_mount(false);return false;}
    if(me->mode==CUE_MOVE)return false;
    bool const candidate=me->mode==CUE_SETTLING?!unstable(sample):unstable(sample);
    if(!candidate) {me->streak=0;me->mount=false;BSP_mount(false);return false;}
    if(me->streak<3)++me->streak;
    if(me->streak<3)return false;
    if(me->mode==CUE_SETTLING)return true;
    if(!me->mount) {me->mount=true;BSP_mount(true);Cue_record(me,STAGE_MOUNT);}
    return false;
}
static void Cue_note(Cue *me) {
    BSP_confirm();
    ++me->sequence;
}
static QState Cue_initial(Cue *me, void const *par) {
    Q_UNUSED_PAR(par);
    QTimeEvt_armX(&me->tick, 10U, 10U);
    return Q_TRAN(&Cue_active);
}
static QState Cue_active(Cue *me, QEvt const *e) {
    switch (e->sig) {
    case Q_INIT_SIG: return Q_TRAN(&Cue_operational);
    case PRODUCT_STATUS_SIG:Cue_reply(me,0,true);return Q_HANDLED();
    case PRODUCT_METRICS_SIG:Product_metric_reply(&me->metric,0,&me->super);return Q_HANDLED();
    case JOURNAL_RESULT_SIG:
        if(Q_EVT_CAST(JournalResultEvt)->operation==JOURNAL_APPEND && !Q_EVT_CAST(JournalResultEvt)->ok)++me->log_errors;
        return Q_HANDLED();
    case PRODUCT_MOVE_SIG: {
        MoveEvt const *request=Q_EVT_CAST(MoveEvt);
        bool const accepted=request->on || me->mode==CUE_MOVE;
        /* Reply describes the acknowledged resulting mode. */
        if(accepted)me->mode=request->on?CUE_MOVE:CUE_SETTLING;
        Cue_reply(me,request->cookie,accepted);
        if(!accepted)return Q_HANDLED();
        return request->on?Q_TRAN(&Cue_move):Q_TRAN(&Cue_settling);
    }
    case PRODUCT_IMU_SIG:
        if(Cue_imu(me,Q_EVT_CAST(ImuEvt)))return Q_TRAN(&Cue_wait);
        return Q_HANDLED();
    case PIR_EDGE_SIG:
        me->raw_pir = Q_EVT_CAST(PirEvt)->high;
        return Q_HANDLED();
    case CUE_TICK_SIG: {
        uint16_t const start=BSP_us();Product_metric_begin(&me->metric,10);
        BSP_work(1U);
        if(me->mode==CUE_SHOW)BSP_led(!me->dim || (((BSP_now()-me->show_ms)/250U)%2U==0U));
        bool const rising = stage_motion_sample(&me->motion, me->raw_pir);
        if (rising) {
            QACTIVE_POST(&me->super, &confirmed, &me->super);
        }
        Product_metric_end(&me->metric,start);
        BSP_work(0U);
        return Q_HANDLED();
    }
    case LIGHT_SAMPLE_SIG: {
        SampleEvt const *sample = Q_EVT_CAST(SampleEvt);
        me->raw = sample->raw;
        me->median = sample->median;
        me->dim = sample->dim;
        return Q_HANDLED();
    }
    default: return Q_SUPER(&QHsm_top);
    }
}
static QState Cue_operational(Cue *me,QEvt const *e) {
    if(e->sig==Q_INIT_SIG)return Q_TRAN(&Cue_wait);
    return Q_SUPER(&Cue_active);
}
static QState Cue_wait(Cue *me, QEvt const *e) {
    switch (e->sig) {
    case Q_ENTRY_SIG:
        me->mode=CUE_WAIT;BSP_led(false);return Q_HANDLED();
    case PIR_CONFIRMED_SIG: return Q_TRAN(&Cue_show);
    default: return Q_SUPER(&Cue_operational);
    }
}
static QState Cue_show(Cue *me, QEvt const *e) {
    switch (e->sig) {
    case Q_ENTRY_SIG:
        me->show_ms = BSP_now();
        me->mode=CUE_SHOW;me->end_ms=me->show_ms+15000U;
        BSP_led(true);
        QTimeEvt_armX(&me->end, 15000U, 0U);
        Cue_note(me);
        Cue_record(me,STAGE_SHOW);
        return Q_HANDLED();
    case Q_EXIT_SIG:
        (void)QTimeEvt_disarm(&me->end);
        BSP_led(false);
        return Q_HANDLED();
    case PIR_CONFIRMED_SIG:
        me->end_ms=BSP_now()+15000U;
        (void)QTimeEvt_rearm(&me->end, 15000U);
        Cue_note(me);
        return Q_HANDLED();
    case SHOW_END_SIG:
        /* An already queued timeout cannot terminate a renewed show. */
        if((int32_t)(BSP_now()-me->end_ms)<0)return Q_HANDLED();
        Cue_record(me,STAGE_WAIT);return Q_TRAN(&Cue_wait);
    default: return Q_SUPER(&Cue_operational);
    }
}
static QState Cue_move(Cue *me,QEvt const *e) {
    if(e->sig==Q_ENTRY_SIG) {
        me->mode=CUE_MOVE;me->mount=false;me->streak=0;
        BSP_led(false);BSP_mount(false);Cue_record(me,STAGE_MOVE);return Q_HANDLED();
    }
    return Q_SUPER(&Cue_active);
}
static QState Cue_settling(Cue *me,QEvt const *e) {
    if(e->sig==Q_ENTRY_SIG) {
        me->mode=CUE_SETTLING;me->streak=0;BSP_led(false);BSP_mount(false);return Q_HANDLED();
    }
    if(e->sig==PRODUCT_IMU_SIG) {
        if(Cue_imu(me,Q_EVT_CAST(ImuEvt))) {Cue_record(me,STAGE_WAIT);return Q_TRAN(&Cue_wait);}
        return Q_HANDLED();
    }
    return Q_SUPER(&Cue_active);
}
static QState Light_initial(Light *me, void const *par) {
    Q_UNUSED_PAR(par);
    QTimeEvt_armX(&me->tick, 50U, 50U);
    return Q_TRAN(&Light_wait);
}
static QState Light_wait(Light *me, QEvt const *e) {
    switch (e->sig) {
    case ADC_TICK_SIG:
        Product_metric_begin(&me->metric,50);
        if (BSP_adc_start()) { return Q_TRAN(&Light_converting); }
        ++me->timeouts;
        ++me->metric.invalid;
        return Q_HANDLED();
    case PRODUCT_METRICS_SIG:Product_metric_reply(&me->metric,1,&me->super);return Q_HANDLED();
    default: return Q_SUPER(&QHsm_top);
    }
}
static QState Light_converting(Light *me, QEvt const *e) {
    switch (e->sig) {
    case Q_ENTRY_SIG:
        me->started=BSP_now();me->deadline=me->started+2U;
        QTimeEvt_armX(&me->timeout, 2U, 0U);
        return Q_HANDLED();
    case Q_EXIT_SIG:
        (void)QTimeEvt_disarm(&me->timeout);
        return Q_HANDLED();
    case ADC_DONE_SIG: {
        uint16_t const start=BSP_us();
        SampleEvt const *input = Q_EVT_CAST(SampleEvt);
        if((int32_t)(input->time_ms-me->started)<0)return Q_HANDLED();
        SampleEvt *sample = Q_NEW(SampleEvt, LIGHT_SAMPLE_SIG);
        sample->raw = input->raw;
        sample->median = stage_light_sample(&me->filter, input->raw);
        sample->dim = me->filter.dim;
        sample->time_ms = input->time_ms;
        sample->sequence = ++me->samples;
        QACTIVE_POST(AO_Cue, &sample->super, &me->super);
        Product_metric_end(&me->metric,start);
        return Q_TRAN(&Light_wait);
    }
    case ADC_TIMEOUT_SIG:
        if((int32_t)(BSP_now()-me->deadline)<0)return Q_HANDLED();
        ++me->timeouts;
        ++me->metric.invalid;
        BSP_adc_abort();
        return Q_TRAN(&Light_wait);
    case PRODUCT_METRICS_SIG:Product_metric_reply(&me->metric,1,&me->super);return Q_HANDLED();
    default: return Q_SUPER(&QHsm_top);
    }
}
static void Console_text(Console *me, char const *text) {
    for (; *text; ++text) {
        if (me->used == sizeof(me->bytes)) { ++me->lost; break; }
        me->bytes[me->head] = *text;
        me->head = (me->head + 1U) % sizeof(me->bytes);
        ++me->used;
    }
}
static bool Console_journal(Console *me,uint8_t operation,uint32_t number,uint32_t cookie) {
    Q_UNUSED_PAR(me);
    JournalEvt *request=Q_NEW_X(JournalEvt,1U,JOURNAL_REQUEST_SIG);
    if(!request)return false;
    request->operation=operation;request->number=number;request->cookie=cookie;
    request->time_ms=BSP_now();request->event=0;
    return QACTIVE_POST_X(AO_Journal,&request->super,1U,&me->super);
}
static void Console_log_next(Console *me) {
    if(!me->log_active || me->log_waiting || me->used>512U)return;
    if(me->log_cursor>me->log_stop) {me->log_active=false;BSP_log_mark(false);Console_text(me,"log end\r\n");return;}
    me->log_waiting=Console_journal(me,JOURNAL_READ,me->log_cursor,me->log_cookie);
    if(!me->log_waiting) {me->log_active=false;BSP_log_mark(false);Console_text(me,"ERR busy\r\n");}
}
static QState Console_activate(Console *me) {
    return me->tx_active?Q_HANDLED():Q_TRAN(&Console_draining);
}
static QState Console_initial(Console *me, void const *par) {
    Q_UNUSED_PAR(par);
    QTimeEvt_armX(&me->report,5000U,5000U);
    return Q_TRAN(&Console_ready);
}
static QState Console_ready(Console *me, QEvt const *e) {
    char line[768];
    switch (e->sig) {
    case Q_INIT_SIG: return Q_TRAN(&Console_idle);
    case CONSOLE_BOOT_SIG:
        Console_text(me, "BOOT StageCue lab5 QP/C=8.1.6 FreeRTOS=11.1.0 tick=1000\r\n");
        (void)BSP_tasks(line, sizeof(line));
        Console_text(me, line);
        return Console_activate(me);
    case CONSOLE_REPORT_SIG: {
        static QEvt const status=QEVT_INITIALIZER(PRODUCT_STATUS_SIG);
        (void)QACTIVE_POST_X(AO_Cue,&status,1U,&me->super);return Q_HANDLED();
    }
    case PRODUCT_REPLY_SIG: {
        StatusEvt const *value=Q_EVT_CAST(StatusEvt);
        static char const * const modes[]={"wait","show","move","settling"};
        if(value->cookie)Console_text(me,!value->accepted?"ERR command\r\n":
            value->mode==CUE_SETTLING?"OK settling\r\n":"OK move\r\n");
        else {
            (void)snprintf(line,sizeof(line),"t_ms=%lu mode=%s pir=%u adc=%u med=%u dim=%u imu=%s mount=%u a_mg=%ld,%ld,%ld log_err=%lu rx_drop=%lu\r\n",
                (unsigned long)value->time_ms,modes[value->mode],value->pir,value->raw,value->median,
                value->dim,value->ready?"ok":"stale",value->mount,
                (long)value->accel[0],(long)value->accel[1],(long)value->accel[2],
                (unsigned long)value->log_errors,(unsigned long)BSP_rx_drops());Console_text(me,line);
        }
        return Console_activate(me);
    }
    case JOURNAL_RESULT_SIG: {
        JournalResultEvt const *value=Q_EVT_CAST(JournalResultEvt);
        if(value->operation==JOURNAL_APPEND) {
            (void)snprintf(line,sizeof(line),"event=%lu t_ms=%lu stored=%lu\r\n",
                (unsigned long)value->record.event,(unsigned long)value->record.uptime_ms,
                (unsigned long)(value->ok?1U:0U));Console_text(me,line);
        } else if(value->cookie==me->log_cookie && me->log_active) {
            me->log_waiting=false;
            if(value->operation==JOURNAL_INFO) {
                me->log_stop=value->latest;me->log_cursor=value->latest>255U?value->latest-255U:1U;
                (void)snprintf(line,sizeof(line),"log begin last=%lu\r\n",(unsigned long)value->latest);Console_text(me,line);
            } else {
                if(value->ok) {
                    (void)snprintf(line,sizeof(line),"log n=%lu t_ms=%lu event=%lu\r\n",
                        (unsigned long)value->record.number,(unsigned long)value->record.uptime_ms,
                        (unsigned long)value->record.event);Console_text(me,line);
                }
                ++me->log_cursor;
            }
            Console_log_next(me);
        } else {
            (void)snprintf(line,sizeof(line),"JOURNAL erases=%lu erase_verify_failures=%lu uncleared_slots=%lu page=%lu blocked=%u errors=%lu\r\n",
                (unsigned long)value->erases,(unsigned long)value->verify_failures,
                (unsigned long)value->uncleared,(unsigned long)value->page,value->blocked,(unsigned long)value->errors);Console_text(me,line);
        }
        return Console_activate(me);
    }
    case PRODUCT_METRIC_SIG: {
        MetricEvt const *value=Q_EVT_CAST(MetricEvt);AppMetric const *m=&value->metric;
        static char const * const names[]={"pir","ldr","imu"};
        (void)snprintf(line,sizeof(line),"task=%s n=%lu miss=%lu late_max_ms=%lu work_max_us=%lu\r\ndetail=%s min_us=%lu avg_us=%lu jitter_max_ms=%lu invalid=%lu\r\n",
            names[value->owner],(unsigned long)m->count,(unsigned long)m->missed,
            (unsigned long)m->late_max,(unsigned long)m->work_max,names[value->owner],
            (unsigned long)m->work_min,(unsigned long)(m->count>m->invalid?m->work_sum/(m->count-m->invalid):0),
            (unsigned long)m->jitter_max,(unsigned long)m->invalid);Console_text(me,line);return Console_activate(me);
    }
    case CONSOLE_LINE_SIG:
        if(me->used>256U) {
            if(!QActive_defer(&me->super,&me->commands,e))Console_text(me,"ERR busy\r\n");
            return Q_HANDLED();
        }
        if (strcmp(Q_EVT_CAST(LineEvt)->text, "tasks") == 0 || !strcmp(Q_EVT_CAST(LineEvt)->text,"STACK")) {
            (void)BSP_tasks(line, sizeof(line)); Console_text(me, line);
        }
        else if(!strcmp(Q_EVT_CAST(LineEvt)->text,"QSTAT") || !strcmp(Q_EVT_CAST(LineEvt)->text,"heap")) {
            (void)BSP_qstat(line,sizeof(line));Console_text(me,line);
            (void)snprintf(line,sizeof(line),"CONSOLE tx_drop=%lu defer_min=%u\r\n",
                (unsigned long)me->lost,(unsigned)QEQueue_getMin(&me->commands));Console_text(me,line);
        }
        else if(!strcmp(Q_EVT_CAST(LineEvt)->text,"status")) {
            static QEvt const query=QEVT_INITIALIZER(PRODUCT_STATUS_SIG);
            if(!QACTIVE_POST_X(AO_Cue,&query,1U,&me->super))Console_text(me,"ERR busy\r\n");
        } else if(!strcmp(Q_EVT_CAST(LineEvt)->text,"metrics")) {
            static QEvt const query=QEVT_INITIALIZER(PRODUCT_METRICS_SIG);
            (void)QACTIVE_POST_X(AO_Cue,&query,1U,&me->super);
            (void)QACTIVE_POST_X(AO_Light,&query,1U,&me->super);
            (void)QACTIVE_POST_X(AO_Imu,&query,1U,&me->super);
            if(!Console_journal(me,JOURNAL_INFO,0,++me->cookie))Console_text(me,"ERR busy\r\n");
        } else if(!strcmp(Q_EVT_CAST(LineEvt)->text,"move on") || !strcmp(Q_EVT_CAST(LineEvt)->text,"move off")) {
            MoveEvt *request=Q_NEW_X(MoveEvt,1U,PRODUCT_MOVE_SIG);
            if(request) {
                request->cookie=++me->cookie;request->on=!strcmp(Q_EVT_CAST(LineEvt)->text,"move on");
                if(!QACTIVE_POST_X(AO_Cue,&request->super,1U,&me->super))Console_text(me,"ERR busy\r\n");
            } else Console_text(me,"ERR busy\r\n");
        } else if(!strcmp(Q_EVT_CAST(LineEvt)->text,"log")) {
            if(me->log_active)Console_text(me,"ERR busy\r\n");
            else {
                me->log_cookie=++me->cookie;
                me->log_waiting=me->log_active=Console_journal(me,JOURNAL_INFO,0,me->log_cookie);
                BSP_log_mark(me->log_active);
                if(!me->log_active)Console_text(me,"ERR busy\r\n");
            }
        } else if(!strcmp(Q_EVT_CAST(LineEvt)->text,"reset"))BSP_reset();
        else if(!strcmp(Q_EVT_CAST(LineEvt)->text,"__overlong__"))Console_text(me,"ERR line\r\n");
#ifdef STAGE_QP_IMU
        else if(!strcmp(Q_EVT_CAST(LineEvt)->text,"i2c fault")||!strcmp(Q_EVT_CAST(LineEvt)->text,"i2c restore")) {
            static FaultEvt const fault={QEVT_INITIALIZER(IMU_FAULT_SIG),0x69};
            static FaultEvt const restore={QEVT_INITIALIZER(IMU_FAULT_SIG),0x68};
            bool const bad=!strcmp(Q_EVT_CAST(LineEvt)->text,"i2c fault");
            bool const ok=QACTIVE_POST_X(AO_Imu,bad?&fault.super:&restore.super,1U,&me->super);
            Console_text(me,ok?(bad?"OK fixture 0x69\r\n":"OK fixture 0x68\r\n"):"ERR busy\r\n");
        }
#endif
        else { Console_text(me, "ERR command\r\n"); }
        return Console_activate(me);
    default: return Q_SUPER(&QHsm_top);
    }
}
static QState Console_idle(Console *me, QEvt const *e) {
    Q_UNUSED_PAR(e);
    return Q_SUPER(&Console_ready);
}
static QState Console_draining(Console *me, QEvt const *e) {
    switch (e->sig) {
    case Q_ENTRY_SIG:
        me->tx_active=true;
        BSP_tx_request();
        return Q_HANDLED();
    case Q_EXIT_SIG:
        me->tx_active=false;
        return Q_HANDLED();
    case CONSOLE_TX_SIG:
        Console_log_next(me);
        for (unsigned sent = 0; sent < 16U && me->used; ++sent) {
            if (!BSP_tx_byte((uint8_t)me->bytes[me->tail])) { break; }
            me->tail = (me->tail + 1U) % sizeof(me->bytes);
            --me->used;
        }
        if(me->used<=256U)(void)QActive_recall(&me->super,&me->commands);
        if (!me->used) { return Q_TRAN(&Console_idle); }
        BSP_tx_request();
        return Q_HANDLED();
    default: return Q_SUPER(&Console_ready);
    }
}
