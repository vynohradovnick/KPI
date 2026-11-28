#ifndef STAGE_JOURNAL_STORE_H
#define STAGE_JOURNAL_STORE_H
#include "stage_journal.h"
#include <stdbool.h>
#include <stdint.h>
enum { JOURNAL_SLOTS_PER_PAGE=128, JOURNAL_SLOT_COUNT=256, JOURNAL_FIRST_PAGE=14 };
enum JournalPoll { JOURNAL_IO_BUSY, JOURNAL_IO_READY, JOURNAL_IO_ERROR };
typedef struct {
    void *context;
    StageRecord (*read)(void *context,unsigned slot);
    bool (*erase)(void *context,unsigned page);
    bool (*program)(void *context,unsigned slot,unsigned half,uint32_t low,uint32_t high);
    enum JournalPoll (*poll)(void *context);
    void (*finish)(void *context);
} JournalIO;
enum JournalPhase {
    JOURNAL_SCAN, JOURNAL_IDLE, JOURNAL_SELECT, JOURNAL_ERASE_WAIT,
    JOURNAL_ERASE_VERIFY, JOURNAL_FIRST_WAIT, JOURNAL_SECOND_WAIT, JOURNAL_READ_SCAN
};
typedef struct {
    JournalIO const *io;
    enum JournalPhase phase;
    StageRecord record;
    StageJournalDiagnostics diagnostics;
    uint32_t latest,deadline,wanted;
    unsigned latest_slot,target,scan,uncleared;
    bool initialized,result_ready,result_ok,reading;
} JournalStore;
uint32_t journal_record_seal(StageRecord const *record);
bool journal_record_valid(StageRecord const *record);
void journal_store_init(JournalStore *store,JournalIO const *io);
bool journal_store_append(JournalStore *store,uint32_t time_ms,enum StageEvent event);
bool journal_store_read(JournalStore *store,uint32_t number);
void journal_store_step(JournalStore *store,uint32_t now_ms);
bool journal_store_take(JournalStore *store,StageRecord *record,bool *ok);
#endif
