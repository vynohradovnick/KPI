#include "app.h"
#include "bus_irq.h"
#include "stage_inputs.h"
#include <string.h>
#ifdef STAGE_QP_PRODUCT
#include "product.h"
#endif

typedef struct {
    QActive super;
    QTimeEvt tick,timeout,retry;
    uint32_t generation,deadline,retry_at,samples,errors;
    int32_t accel[3],gyro[3];
    uint8_t address,phase,who;
    bool ready;
#ifdef STAGE_QP_PRODUCT
    AppMetric metric;
#endif
} Imu;
enum { WHO,WAKE,FRAME };
static Imu imu;
QActive * const AO_Imu=&imu.super;
static QState Imu_initial(Imu *me,void const *par);
static QState Imu_active(Imu *me,QEvt const *e);
static QState Imu_wait(Imu *me,QEvt const *e);
static QState Imu_transfer(Imu *me,QEvt const *e);
static QState Imu_retry(Imu *me,QEvt const *e);
static bool due(uint32_t now,uint32_t deadline) { return (int32_t)(now-deadline)>=0; }

void Imu_ctor(void) {
    QActive_ctor(AO_Imu,Q_STATE_CAST(&Imu_initial));
    QTimeEvt_ctorX(&imu.tick,AO_Imu,IMU_TICK_SIG,0U);
    QTimeEvt_ctorX(&imu.timeout,AO_Imu,BUS_TIMEOUT_SIG,0U);
    QTimeEvt_ctorX(&imu.retry,AO_Imu,IMU_RETRY_SIG,0U);
    imu.address=0x68;
}
static bool request(Imu *me) {
    ++me->generation;
    return BSP_bus_start(me->generation,me->address,
        me->phase==WHO?0x75:me->phase==WAKE?0x6b:0x3b,
        me->phase!=WAKE,1U,me->phase==FRAME?14U:1U);
}
static void report(Imu *me) {
    ImuEvt *sample=Q_NEW(ImuEvt,CONSOLE_IMU_SIG);
    sample->time_ms=BSP_now();sample->errors=me->errors;
    sample->ready=me->ready;sample->who=me->who;
    memcpy(sample->accel,me->accel,sizeof(me->accel));
    memcpy(sample->gyro,me->gyro,sizeof(me->gyro));
    StageBusInfo const info=BSP_bus_info();
    sample->bus_started=info.started;sample->bus_rejected=info.rejected;
    sample->bus_status=info.status;sample->bus_gpio=info.gpio;
#ifdef STAGE_QP_PRODUCT
    sample->super.sig=PRODUCT_IMU_SIG;
    QACTIVE_POST(AO_Cue,&sample->super,&me->super);
#else
    QACTIVE_POST(AO_Console,&sample->super,&me->super);
#endif
}
static QState Imu_initial(Imu *me,void const *par) {
    Q_UNUSED_PAR(par);QTimeEvt_armX(&me->tick,20U,20U);
    return Q_TRAN(&Imu_active);
}
static QState Imu_active(Imu *me,QEvt const *e) {
    switch(e->sig) {
    case Q_INIT_SIG:return Q_TRAN(&Imu_wait);
    case IMU_FAULT_SIG:
        me->address=Q_EVT_CAST(FaultEvt)->address;
        ++me->generation;
        return Q_TRAN(&Imu_retry);
#ifdef STAGE_QP_PRODUCT
    case PRODUCT_METRICS_SIG:Product_metric_reply(&me->metric,2,&me->super);return Q_HANDLED();
    case IMU_TICK_SIG: {
        uint16_t const start=BSP_us();Product_metric_begin(&me->metric,20U);
        Product_metric_end(&me->metric,start);return Q_HANDLED();
    }
#endif
    default:return Q_SUPER(&QHsm_top);
    }
}
static QState Imu_wait(Imu *me,QEvt const *e) {
    switch(e->sig) {
    case IMU_TICK_SIG: {
#ifdef STAGE_QP_PRODUCT
        uint16_t const start=BSP_us();
        Product_metric_begin(&me->metric,20U);
#endif
        me->phase=me->ready?FRAME:WHO;
        bool const accepted=request(me);
#ifdef STAGE_QP_PRODUCT
        Product_metric_end(&me->metric,start);
#endif
        return accepted?Q_TRAN(&Imu_transfer):Q_TRAN(&Imu_retry);
    }
    default:return Q_SUPER(&Imu_active);
    }
}
static QState Imu_transfer(Imu *me,QEvt const *e) {
    switch(e->sig) {
    case Q_ENTRY_SIG:
        me->deadline=BSP_now()+5U;QTimeEvt_armX(&me->timeout,5U,0U);return Q_HANDLED();
    case Q_EXIT_SIG:(void)QTimeEvt_disarm(&me->timeout);return Q_HANDLED();
    case BUS_TIMEOUT_SIG:
        if(!due(BSP_now(),me->deadline))return Q_HANDLED();
        return Q_TRAN(&Imu_retry);
    case BUS_DONE_SIG: {
        BusEvt const *done=Q_EVT_CAST(BusEvt);
        if(done->generation!=me->generation)return Q_HANDLED();
        if(done->error)return Q_TRAN(&Imu_retry);
        if(me->phase==WHO) {
            if(done->length!=1U || done->bytes[0]!=0x68U)return Q_TRAN(&Imu_retry);
            me->who=done->bytes[0];me->phase=WAKE;
        } else if(me->phase==WAKE) {
            me->ready=true;me->phase=FRAME;
        } else {
            if(done->length!=14U)return Q_TRAN(&Imu_retry);
            for(unsigned i=0;i<3;++i) {
                me->accel[i]=stage_accel_mg(done->bytes+2*i);
                me->gyro[i]=stage_gyro_mdps(done->bytes+8+2*i);
            }
#ifdef STAGE_QP_PRODUCT
            ++me->samples;report(me);
#else
            if(++me->samples==1U || me->samples%50U==0U)report(me);
#endif
            return Q_TRAN(&Imu_wait);
        }
        return request(me)?Q_TRAN(&Imu_transfer):Q_TRAN(&Imu_retry);
    }
    default:return Q_SUPER(&Imu_active);
    }
}
static QState Imu_retry(Imu *me,QEvt const *e) {
    switch(e->sig) {
    case Q_ENTRY_SIG:
        BSP_bus_abort();me->ready=false;++me->errors;report(me);
        me->retry_at=BSP_now()+500U;QTimeEvt_armX(&me->retry,500U,0U);return Q_HANDLED();
    case Q_EXIT_SIG:(void)QTimeEvt_disarm(&me->retry);return Q_HANDLED();
    case IMU_RETRY_SIG:
        if(!due(BSP_now(),me->retry_at))return Q_HANDLED();
        me->phase=WHO;
        return request(me)?Q_TRAN(&Imu_transfer):Q_TRAN(&Imu_retry);
    default:return Q_SUPER(&Imu_active);
    }
}
