#include "product.h"
#include <string.h>
Q_DEFINE_THIS_MODULE("stage_journal_ao")
typedef struct {
    QActive super; QTimeEvt step; JournalStore store;
    QEQueue deferred; QEvtPtr storage[8];
    JournalEvt request; uint32_t errors,reply_drops;
} Journal;
static Journal journal;
QActive * const AO_Journal=&journal.super;
static QState Journal_initial(Journal *me,void const *par);
static QState Journal_active(Journal *me,QEvt const *e);
static QState Journal_idle(Journal *me,QEvt const *e);
static QState Journal_busy(Journal *me,QEvt const *e);
static void reply(Journal *me,StageRecord const *record,bool ok) {
    JournalResultEvt *event=Q_NEW(JournalResultEvt,JOURNAL_RESULT_SIG);
    event->record=*record;event->cookie=me->request.cookie;
    event->operation=me->request.operation;event->ok=ok;
    event->latest=me->store.latest;event->errors=me->errors;
    event->erases=me->store.diagnostics.erase_calls;
    event->verify_failures=me->store.diagnostics.erase_verify_failures;
    event->uncleared=me->store.diagnostics.last_uncleared_slots;
    event->page=me->store.diagnostics.last_page;
    event->blocked=me->store.diagnostics.blocked;
    /* Console owns all text; Cue receives the same immutable result. */
    Product_broadcast(&event->super,&me->super);
}
void Journal_ctor(void) {
    QActive_ctor(AO_Journal,Q_STATE_CAST(&Journal_initial));
    QTimeEvt_ctorX(&journal.step,AO_Journal,JOURNAL_STEP_SIG,0U);
    QEQueue_init(&journal.deferred,journal.storage,Q_DIM(journal.storage));
}
static QState Journal_initial(Journal *me,void const *par) {
    Q_UNUSED_PAR(par);journal_store_init(&me->store,BSP_journal_io());
    return Q_TRAN(&Journal_busy);
}
static QState Journal_active(Journal *me,QEvt const *e) {
    if(e->sig==JOURNAL_REQUEST_SIG) {
        if(!QActive_defer(&me->super,&me->deferred,e)) {
            ++me->errors;
            JournalResultEvt *error=Q_NEW(JournalResultEvt,JOURNAL_RESULT_SIG);
            memset((char *)error+sizeof(QEvt),0,sizeof(*error)-sizeof(QEvt));
            error->cookie=Q_EVT_CAST(JournalEvt)->cookie;
            error->operation=Q_EVT_CAST(JournalEvt)->operation;
            error->record.uptime_ms=Q_EVT_CAST(JournalEvt)->time_ms;
            error->record.event=Q_EVT_CAST(JournalEvt)->event;
            error->errors=me->errors;error->latest=me->store.latest;
            Product_broadcast(&error->super,&me->super);
        }
        return Q_HANDLED();
    }
    return Q_SUPER(&QHsm_top);
}
static QState Journal_idle(Journal *me,QEvt const *e) {
    switch(e->sig) {
    case Q_ENTRY_SIG:
        (void)QActive_recall(&me->super,&me->deferred);return Q_HANDLED();
    case JOURNAL_REQUEST_SIG: {
        me->request=*Q_EVT_CAST(JournalEvt);
        if(me->request.operation==JOURNAL_INFO) {
            StageRecord const empty={0};reply(me,&empty,true);
            (void)QActive_recall(&me->super,&me->deferred);return Q_HANDLED();
        }
        bool const accepted=me->request.operation==JOURNAL_APPEND?
            journal_store_append(&me->store,me->request.time_ms,(enum StageEvent)me->request.event):
            journal_store_read(&me->store,me->request.number);
        if(accepted) {
            if(me->request.operation==JOURNAL_APPEND)BSP_journal_mark(true);
            return Q_TRAN(&Journal_busy);
        }
        ++me->errors;
        StageRecord const rejected={0,me->request.time_ms,me->request.event,0};
        reply(me,&rejected,false);(void)QActive_recall(&me->super,&me->deferred);
        return Q_HANDLED();
    }
    default:return Q_SUPER(&Journal_active);
    }
}
static QState Journal_busy(Journal *me,QEvt const *e) {
    switch(e->sig) {
    case Q_ENTRY_SIG:QTimeEvt_armX(&me->step,1U,0U);return Q_HANDLED();
    case Q_EXIT_SIG:(void)QTimeEvt_disarm(&me->step);return Q_HANDLED();
    case JOURNAL_STEP_SIG: {
        journal_store_step(&me->store,BSP_now());
        StageRecord record;bool ok;
        if(journal_store_take(&me->store,&record,&ok)) {
            if(me->request.operation==JOURNAL_APPEND)BSP_journal_mark(false);
            if(!ok)++me->errors;
            reply(me,&record,ok);return Q_TRAN(&Journal_idle);
        }
        if(me->store.initialized && me->store.phase==JOURNAL_IDLE)return Q_TRAN(&Journal_idle);
        (void)QTimeEvt_rearm(&me->step,1U);return Q_HANDLED();
    }
    default:return Q_SUPER(&Journal_active);
    }
}
