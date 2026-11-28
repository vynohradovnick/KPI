#include "app.h"
#include "stage_inputs.h"
#include <stdio.h>
#include <string.h>
Q_DEFINE_THIS_MODULE("stage_qp")

typedef struct {
    QActive super;
    QTimeEvt tick, end;
    StageMotion motion;
    uint32_t show_ms, sequence;
    uint16_t raw, median;
    bool dim, raw_pir;
} Cue;
typedef struct {
    QActive super;
    QTimeEvt tick, timeout;
    StageLight filter;
    uint32_t samples, timeouts;
} Light;
typedef struct {
    QActive super;
    QTimeEvt tx;
    char bytes[1024];
    uint16_t head, tail, used;
    uint32_t lost;
    bool tx_active;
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
static QState Light_initial(Light *me, void const *par);
static QState Light_wait(Light *me, QEvt const *e);
static QState Light_converting(Light *me, QEvt const *e);
static QState Console_initial(Console *me, void const *par);
static QState Console_ready(Console *me, QEvt const *e);
static QState Console_idle(Console *me, QEvt const *e);
static QState Console_draining(Console *me, QEvt const *e);
static QEvt const confirmed = QEVT_INITIALIZER(PIR_CONFIRMED_SIG);

void Stage_ctor(void) {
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
    QTimeEvt_ctorX(&console.tx, AO_Console, CONSOLE_TX_SIG, 0U);
}
static void Cue_note(Cue *me) {
    BSP_confirm();
    SampleEvt *note = Q_NEW(SampleEvt, CONSOLE_NOTE_SIG);
    note->sequence = ++me->sequence;
    note->time_ms = BSP_now();
    note->raw = me->raw;
    note->median = me->median;
    note->dim = me->dim;
    QACTIVE_POST(AO_Console, &note->super, &me->super);
}
static QState Cue_initial(Cue *me, void const *par) {
    Q_UNUSED_PAR(par);
    QTimeEvt_armX(&me->tick, 10U, 10U);
    return Q_TRAN(&Cue_active);
}
static QState Cue_active(Cue *me, QEvt const *e) {
    switch (e->sig) {
    case Q_INIT_SIG: return Q_TRAN(&Cue_wait);
    case PIR_EDGE_SIG:
        me->raw_pir = Q_EVT_CAST(PirEvt)->high;
        return Q_HANDLED();
    case CUE_TICK_SIG: {
        BSP_work(1U);
        bool const rising = stage_motion_sample(&me->motion, me->raw_pir);
        if (rising) {
            QACTIVE_POST(&me->super, &confirmed, &me->super);
        }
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
static QState Cue_wait(Cue *me, QEvt const *e) {
    switch (e->sig) {
    case Q_ENTRY_SIG: BSP_led(false); return Q_HANDLED();
    case PIR_CONFIRMED_SIG: return Q_TRAN(&Cue_show);
    default: return Q_SUPER(&Cue_active);
    }
}
static QState Cue_show(Cue *me, QEvt const *e) {
    switch (e->sig) {
    case Q_ENTRY_SIG:
        me->show_ms = BSP_now();
        BSP_led(true);
        QTimeEvt_armX(&me->end, 15000U, 0U);
        Cue_note(me);
        return Q_HANDLED();
    case Q_EXIT_SIG:
        (void)QTimeEvt_disarm(&me->end);
        BSP_led(false);
        return Q_HANDLED();
    case CUE_TICK_SIG:
        BSP_led(!me->dim || (((BSP_now() - me->show_ms) / 250U) % 2U == 0U));
        return Q_SUPER(&Cue_active);
    case PIR_CONFIRMED_SIG:
        (void)QTimeEvt_rearm(&me->end, 15000U);
        Cue_note(me);
        return Q_HANDLED();
    case SHOW_END_SIG: return Q_TRAN(&Cue_wait);
    default: return Q_SUPER(&Cue_active);
    }
}
static QState Light_initial(Light *me, void const *par) {
    Q_UNUSED_PAR(par);
    QTimeEvt_armX(&me->tick, 50U, 50U);
    return Q_TRAN(&Light_wait);
}
static QState Light_wait(Light *me, QEvt const *e) {
    switch (e->sig) {
    case ADC_TICK_SIG:
        if (BSP_adc_start()) { return Q_TRAN(&Light_converting); }
        ++me->timeouts;
        return Q_HANDLED();
    default: return Q_SUPER(&QHsm_top);
    }
}
static QState Light_converting(Light *me, QEvt const *e) {
    switch (e->sig) {
    case Q_ENTRY_SIG:
        QTimeEvt_armX(&me->timeout, 2U, 0U);
        return Q_HANDLED();
    case Q_EXIT_SIG:
        (void)QTimeEvt_disarm(&me->timeout);
        return Q_HANDLED();
    case ADC_DONE_SIG: {
        SampleEvt const *input = Q_EVT_CAST(SampleEvt);
        SampleEvt *sample = Q_NEW(SampleEvt, LIGHT_SAMPLE_SIG);
        sample->raw = input->raw;
        sample->median = stage_light_sample(&me->filter, input->raw);
        sample->dim = me->filter.dim;
        sample->time_ms = input->time_ms;
        sample->sequence = ++me->samples;
        QACTIVE_POST(AO_Cue, &sample->super, &me->super);
        return Q_TRAN(&Light_wait);
    }
    case ADC_TIMEOUT_SIG:
        ++me->timeouts;
        BSP_adc_abort();
        return Q_TRAN(&Light_wait);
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
static QState Console_activate(Console *me) {
    return me->tx_active?Q_HANDLED():Q_TRAN(&Console_draining);
}
static QState Console_initial(Console *me, void const *par) {
    Q_UNUSED_PAR(par);
    return Q_TRAN(&Console_ready);
}
static QState Console_ready(Console *me, QEvt const *e) {
    char line[768];
    switch (e->sig) {
    case Q_INIT_SIG: return Q_TRAN(&Console_idle);
    case CONSOLE_BOOT_SIG:
        Console_text(me, "BOOT StageCue lab5 integration QP/C=8.1.6 FreeRTOS=11.1.0 tick=1000\r\n");
        (void)BSP_tasks(line, sizeof(line));
        Console_text(me, line);
        return Console_activate(me);
    case CONSOLE_NOTE_SIG: {
        SampleEvt const *note = Q_EVT_CAST(SampleEvt);
        (void)snprintf(line, sizeof(line), "QP PIR_CONFIRMED n=%lu t_ms=%lu adc=%u med=%u dim=%u\r\n",
            (unsigned long)note->sequence, (unsigned long)note->time_ms,
            note->raw, note->median, note->dim);
        Console_text(me, line);
        return Console_activate(me);
    }
#ifdef STAGE_QP_IMU
    case CONSOLE_IMU_SIG: {
        ImuEvt const *sample=Q_EVT_CAST(ImuEvt);
        (void)snprintf(line,sizeof(line),"IMU t_ms=%lu ready=%u who=%u a_mg=%ld,%ld,%ld g_mdps=%ld,%ld,%ld errors=%lu bus_start=%lu bus_reject=%lu bus_flags=%lu bus_gpio=%lu\r\n",
            (unsigned long)sample->time_ms,sample->ready,sample->who,
            (long)sample->accel[0],(long)sample->accel[1],(long)sample->accel[2],
            (long)sample->gyro[0],(long)sample->gyro[1],(long)sample->gyro[2],(unsigned long)sample->errors,
            (unsigned long)sample->bus_started,(unsigned long)sample->bus_rejected,
            (unsigned long)sample->bus_status,(unsigned long)sample->bus_gpio);
        Console_text(me,line);return Console_activate(me);
    }
#endif
    case CONSOLE_LINE_SIG:
        if (strcmp(Q_EVT_CAST(LineEvt)->text, "tasks") == 0) {
            (void)BSP_tasks(line, sizeof(line)); Console_text(me, line);
        }
#ifdef STAGE_QP_IMU
        else if(!strcmp(Q_EVT_CAST(LineEvt)->text,"i2c fault")||!strcmp(Q_EVT_CAST(LineEvt)->text,"i2c restore")) {
            static FaultEvt const fault={QEVT_INITIALIZER(IMU_FAULT_SIG),0x69};
            static FaultEvt const restore={QEVT_INITIALIZER(IMU_FAULT_SIG),0x68};
            bool const bad=!strcmp(Q_EVT_CAST(LineEvt)->text,"i2c fault");
            bool const ok=QACTIVE_POST_X(AO_Imu,bad?&fault.super:&restore.super,1U,&me->super);
            Console_text(me,ok?(bad?"OK fixture 0x69\r\n":"OK fixture 0x68\r\n"):"ERR busy\r\n");
        }
#endif
        else { Console_text(me, "ERR integration command\r\n"); }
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
        QTimeEvt_armX(&me->tx, 1U, 0U);
        return Q_HANDLED();
    case Q_EXIT_SIG:
        me->tx_active=false;
        (void)QTimeEvt_disarm(&me->tx);
        return Q_HANDLED();
    case CONSOLE_TX_SIG:
        for (unsigned sent = 0; sent < 16U && me->used; ++sent) {
            if (!BSP_tx_byte((uint8_t)me->bytes[me->tail])) { break; }
            me->tail = (me->tail + 1U) % sizeof(me->bytes);
            --me->used;
        }
        if (!me->used) { return Q_TRAN(&Console_idle); }
        (void)QTimeEvt_rearm(&me->tx,1U);
        return Q_HANDLED();
    default: return Q_SUPER(&Console_ready);
    }
}
