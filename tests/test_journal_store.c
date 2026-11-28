#include "journal_store.h"
#include <assert.h>
#include <setjmp.h>
#include <stdio.h>
#include <string.h>

static struct {
    unsigned char bytes[JOURNAL_SLOT_COUNT][16];
    unsigned busy,written;
    int cut;
    bool active,bad_erase,hang;
} media;
static uint32_t clock_ms;
static jmp_buf power_cut;
static StageRecord read_slot(void *context,unsigned slot) {
    (void)context;assert(slot<JOURNAL_SLOT_COUNT);
    StageRecord r;memcpy(&r,media.bytes[slot],sizeof(r));return r;
}
static bool erase(void *context,unsigned page) {
    (void)context;assert(page<2 && !media.active);
    if(!media.bad_erase)memset(media.bytes+page*JOURNAL_SLOTS_PER_PAGE,255,JOURNAL_SLOTS_PER_PAGE*16);
    media.active=true;media.busy=1;return true;
}
static bool program(void *context,unsigned slot,unsigned half,uint32_t low,uint32_t high) {
    (void)context;assert(slot<JOURNAL_SLOT_COUNT && half<2 && !media.active);
    unsigned char bytes[8];memcpy(bytes,&low,4);memcpy(bytes+4,&high,4);
    media.active=true;media.busy=1;
    for(unsigned i=0;i<8;++i) {
        if(media.cut>=0 && media.written==(unsigned)media.cut)longjmp(power_cut,1);
        media.bytes[slot][half*8+i]&=bytes[i];++media.written;
    }
    if(media.cut>=0 && media.written==(unsigned)media.cut)longjmp(power_cut,1);
    return true;
}
static enum JournalPoll poll(void *context) {
    (void)context;assert(media.active);
    if(media.hang)return JOURNAL_IO_BUSY;
    if(media.busy) {--media.busy;return JOURNAL_IO_BUSY;}
    return JOURNAL_IO_READY;
}
static void finish(void *context) { (void)context;assert(media.active);media.active=false; }
static JournalIO const io={NULL,read_slot,erase,program,poll,finish};
static void reset_media(void) {
    memset(&media,0,sizeof(media));memset(media.bytes,255,sizeof(media.bytes));media.cut=-1;
}
static void boot(JournalStore *store) {
    journal_store_init(store,&io);
    for(unsigned i=0;i<100 && !store->initialized;++i)journal_store_step(store,clock_ms++);
    assert(store->initialized && store->phase==JOURNAL_IDLE);
}
static bool complete(JournalStore *store,StageRecord *record) {
    for(unsigned i=0;i<1000;++i) {
        journal_store_step(store,clock_ms++);
        bool ok;
        if(journal_store_take(store,record,&ok))return ok;
    }
    assert(!"Journal operation did not terminate");return false;
}
static bool append(JournalStore *store,uint32_t time) {
    StageRecord record;
    assert(journal_store_append(store,time,STAGE_SHOW));return complete(store,&record);
}
int main(void) {
    JournalStore store;StageRecord record;
    for(int boundary=0;boundary<=16;++boundary) {
        reset_media();boot(&store);
        for(unsigned n=1;n<=42;++n)assert(append(&store,n*100));
        unsigned char prefix[42*16];memcpy(prefix,media.bytes,sizeof(prefix));
        media.written=0;media.cut=boundary;
        if(setjmp(power_cut)==0) {
            assert(journal_store_append(&store,4300,STAGE_WAIT));
            (void)complete(&store,&record);assert(!"Expected the selected power cut");
        }
        media.cut=-1;media.active=false;media.busy=0;boot(&store);
        assert(!memcmp(prefix,media.bytes,sizeof(prefix)));
        assert(store.latest==(boundary==16?43U:42U));
        assert(append(&store,4400));
        assert(store.latest==(boundary==16?44U:43U));
        for(unsigned n=1;n<=42;++n) {
            assert(journal_store_read(&store,n));assert(complete(&store,&record));
            assert(record.number==n && record.uptime_ms==n*100 && journal_record_valid(&record));
        }
    }
    reset_media();boot(&store);
    for(unsigned n=1;n<=512;++n)assert(append(&store,n));
    assert(store.latest==512 && store.diagnostics.erase_calls==3);
    assert(journal_store_read(&store,256));assert(!complete(&store,&record));
    assert(journal_store_read(&store,257));assert(complete(&store,&record) && record.number==257);
    assert(journal_store_read(&store,512));assert(complete(&store,&record) && record.number==512);

    reset_media();boot(&store);
    for(unsigned n=1;n<=256;++n)assert(append(&store,n));
    unsigned char previous[sizeof(media.bytes)];memcpy(previous,media.bytes,sizeof(previous));
    media.bad_erase=true;assert(!append(&store,257));
    assert(store.latest==256 && store.diagnostics.blocked && store.diagnostics.erase_verify_failures==1);
    assert(store.diagnostics.last_uncleared_slots==128 && !memcmp(previous,media.bytes,sizeof(previous)));
    assert(!journal_store_append(&store,258,STAGE_SHOW));
    assert(journal_store_read(&store,1));assert(complete(&store,&record) && record.number==1);

    reset_media();boot(&store);media.hang=true;assert(!append(&store,1));
    assert(store.diagnostics.blocked && store.latest==0);
    puts("Journal steps:17powercuts preserve42records/recover;512writes/rotation;falseerase preserves256;busy timeout terminates");
}
