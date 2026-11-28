#include "journal_store.h"
#include <string.h>

_Static_assert(sizeof(StageRecord)==16,"Journal record format");
uint32_t journal_record_seal(StageRecord const *record) {
    uint32_t const fields[]={record->number,record->uptime_ms,record->event};
    uint32_t crc=0xffffffffU;
    for(unsigned i=0;i<3;++i) {
        uint32_t word=fields[i];
        for(unsigned bit=0;bit<32;++bit) {
            uint32_t const carry=(crc^word)&1U;crc>>=1;
            if(carry)crc^=0xedb88320U;
            word>>=1;
        }
    }
    return crc&0x7fffffffU;
}
bool journal_record_valid(StageRecord const *record) {
    return record->number && record->number!=UINT32_MAX &&
        record->event>=STAGE_SHOW && record->event<=STAGE_IMU_BACK &&
        record->seal==journal_record_seal(record);
}
static bool blank(StageRecord const *r) {
    return (r->number&r->uptime_ms&r->event&r->seal)==UINT32_MAX;
}
static void result(JournalStore *s,bool ok) {
    s->result_ok=ok;s->result_ready=true;s->phase=JOURNAL_IDLE;
}
void journal_store_init(JournalStore *s,JournalIO const *io) {
    memset(s,0,sizeof(*s));s->io=io;s->phase=JOURNAL_SCAN;
}
bool journal_store_append(JournalStore *s,uint32_t time_ms,enum StageEvent event) {
    if(!s->initialized || s->phase!=JOURNAL_IDLE || s->result_ready || s->diagnostics.blocked ||
       s->latest>=UINT32_MAX-1U || event<STAGE_SHOW || event>STAGE_IMU_BACK)return false;
    s->record=(StageRecord){s->latest+1U,time_ms,event,0};
    s->record.seal=journal_record_seal(&s->record);s->reading=false;
    s->target=s->latest?s->latest_slot+1U:0U;s->phase=JOURNAL_SELECT;
    return true;
}
bool journal_store_read(JournalStore *s,uint32_t number) {
    if(!s->initialized || s->phase!=JOURNAL_IDLE || s->result_ready)return false;
    s->wanted=number;s->scan=0;s->reading=true;s->record=(StageRecord){0};
    s->phase=JOURNAL_READ_SCAN;return true;
}
bool journal_store_take(JournalStore *s,StageRecord *record,bool *ok) {
    if(!s->result_ready)return false;
    *record=s->record;*ok=s->result_ok;s->result_ready=false;return true;
}
static void first_program(JournalStore *s,uint32_t now) {
    if(!s->io->program(s->io->context,s->target,0,s->record.number,s->record.uptime_ms)) {
        result(s,false);return;
    }
    s->deadline=now+10U;s->phase=JOURNAL_FIRST_WAIT;
}
static bool wait_done(JournalStore *s,uint32_t now) {
    enum JournalPoll const poll=s->io->poll(s->io->context);
    if(poll==JOURNAL_IO_BUSY) {
        if((int32_t)(now-s->deadline)>=0) {
            s->diagnostics.blocked=true;result(s,false);
        }
        return false;
    }
    s->io->finish(s->io->context);
    if(poll==JOURNAL_IO_ERROR) {result(s,false);return false;}
    return true;
}
void journal_store_step(JournalStore *s,uint32_t now) {
    switch(s->phase) {
    case JOURNAL_SCAN:
        for(unsigned n=0;n<8 && s->scan<JOURNAL_SLOT_COUNT;++n,++s->scan) {
            StageRecord const record=s->io->read(s->io->context,s->scan);
            if(record.number>s->latest && journal_record_valid(&record)) {
                s->latest=record.number;s->latest_slot=s->scan;
            }
        }
        if(s->scan==JOURNAL_SLOT_COUNT) {s->initialized=true;s->phase=JOURNAL_IDLE;}
        break;
    case JOURNAL_READ_SCAN:
        for(unsigned n=0;n<8 && s->scan<JOURNAL_SLOT_COUNT;++n,++s->scan) {
            StageRecord const record=s->io->read(s->io->context,s->scan);
            if(record.number==s->wanted && journal_record_valid(&record)) {
                s->record=record;result(s,true);return;
            }
        }
        if(s->scan==JOURNAL_SLOT_COUNT)result(s,false);
        break;
    case JOURNAL_SELECT: {
        unsigned const end=s->latest?((s->latest_slot/JOURNAL_SLOTS_PER_PAGE)+1U)*JOURNAL_SLOTS_PER_PAGE:JOURNAL_SLOTS_PER_PAGE;
        for(unsigned n=0;n<8 && s->target<end;++n,++s->target) {
            StageRecord const record=s->io->read(s->io->context,s->target);
            if(blank(&record)) {first_program(s,now);return;}
        }
        if(s->target==end) {
            unsigned const page=(s->latest_slot/JOURNAL_SLOTS_PER_PAGE)^1U;
            s->target=page*JOURNAL_SLOTS_PER_PAGE;
            ++s->diagnostics.erase_calls;s->diagnostics.last_page=JOURNAL_FIRST_PAGE+page;
            if(!s->io->erase(s->io->context,page)) {result(s,false);return;}
            s->deadline=now+50U;s->phase=JOURNAL_ERASE_WAIT;
        }
        break;
    }
    case JOURNAL_ERASE_WAIT:
        if(wait_done(s,now)) {s->scan=0;s->uncleared=0;s->phase=JOURNAL_ERASE_VERIFY;}
        break;
    case JOURNAL_ERASE_VERIFY:
        for(unsigned n=0;n<8 && s->scan<JOURNAL_SLOTS_PER_PAGE;++n,++s->scan) {
            StageRecord const record=s->io->read(s->io->context,s->target+s->scan);
            if(!blank(&record))++s->uncleared;
        }
        if(s->scan==JOURNAL_SLOTS_PER_PAGE) {
            s->diagnostics.last_uncleared_slots=s->uncleared;
            if(s->uncleared) {
                ++s->diagnostics.erase_verify_failures;s->diagnostics.blocked=true;result(s,false);
            } else first_program(s,now);
        }
        break;
    case JOURNAL_FIRST_WAIT:
        if(wait_done(s,now)) {
            if(!s->io->program(s->io->context,s->target,1,s->record.event,s->record.seal)) {result(s,false);return;}
            s->deadline=now+10U;s->phase=JOURNAL_SECOND_WAIT;
        }
        break;
    case JOURNAL_SECOND_WAIT:
        if(wait_done(s,now)) {
            StageRecord const saved=s->io->read(s->io->context,s->target);
            bool const ok=journal_record_valid(&saved) && !memcmp(&saved,&s->record,sizeof(saved));
            if(ok) {s->latest=saved.number;s->latest_slot=s->target;}
            result(s,ok);
        }
        break;
    case JOURNAL_IDLE:break;
    }
}
