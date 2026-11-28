#include "product.h"
void Product_metric_begin(AppMetric *m,uint32_t period) {
    uint32_t const now=BSP_now();
    if(!m->count)m->expected=now;
    uint32_t const late=now-m->expected;
    if(late<0x80000000U) {
        uint32_t const skipped=late/period;m->missed+=skipped;
        if(late>m->late_max)m->late_max=late;
        m->expected+=(skipped+1U)*period;
    } else m->expected+=period;
    if(m->count) {
        uint32_t const delta=now-m->previous;
        uint32_t const jitter=delta>period?delta-period:period-delta;
        if(jitter>m->jitter_max)m->jitter_max=jitter;
    }
    m->previous=now;++m->count;
}
void Product_metric_end(AppMetric *m,uint16_t start) {
    if(BSP_now()-m->previous>=65U) {++m->invalid;return;}
    uint32_t const used=(uint16_t)(BSP_us()-start);
    if(m->count-m->invalid==1U || used<m->work_min)m->work_min=used;
    if(used>m->work_max)m->work_max=used;
    m->work_sum+=used;
}
void Product_metric_reply(AppMetric const *m,uint8_t owner,QActive const *sender) {
    Q_UNUSED_PAR(sender);
    MetricEvt *event=Q_NEW(MetricEvt,PRODUCT_METRIC_SIG);
    event->metric=*m;event->owner=owner;
    QACTIVE_POST(AO_Console,&event->super,sender);
}
void Product_broadcast(QEvt const *e,QActive const *sender) {
    Q_UNUSED_PAR(sender);
    QEvt const *hold=NULL;Q_NEW_REF(hold,QEvt);
    QACTIVE_POST(AO_Cue,hold,sender);
    QACTIVE_POST(AO_Console,hold,sender);
    Q_DELETE_REF(hold);
}
