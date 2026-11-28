/* STM32C031 Flash adapter: each RTC step starts or checks one operation. */
#include "main.h"
#include "journal_store.h"
#define ERRORS (FLASH_SR_OPERR|FLASH_SR_PROGERR|FLASH_SR_WRPERR|FLASH_SR_PGAERR|FLASH_SR_SIZERR|FLASH_SR_PGSERR|FLASH_SR_MISERR|FLASH_SR_FASTERR)
static uintptr_t slot_address(unsigned slot) {
    return FLASH_BASE+JOURNAL_FIRST_PAGE*FLASH_PAGE_SIZE+slot*sizeof(StageRecord);
}
static StageRecord read_slot(void *context,unsigned slot) {
    (void)context;return *(StageRecord const volatile *)slot_address(slot);
}
static bool begin(void) {
    if(FLASH->SR&FLASH_SR_BSY1)return false;
    if(FLASH->CR&FLASH_CR_LOCK) {FLASH->KEYR=FLASH_KEY1;FLASH->KEYR=FLASH_KEY2;}
    if(FLASH->CR&FLASH_CR_LOCK)return false;
    FLASH->SR=ERRORS|FLASH_SR_EOP;
    FLASH->CR&=~(FLASH_CR_PG|FLASH_CR_PER|FLASH_CR_PNB);
    return true;
}
static bool erase_page(void *context,unsigned page) {
    (void)context;if(page>=2 || !begin())return false;
    FLASH->CR=(FLASH->CR&~FLASH_CR_PNB)|FLASH_CR_PER|
        ((JOURNAL_FIRST_PAGE+page)<<FLASH_CR_PNB_Pos);
    FLASH->CR|=FLASH_CR_STRT;return true;
}
static bool program_half(void *context,unsigned slot,unsigned half,uint32_t low,uint32_t high) {
    (void)context;if(slot>=JOURNAL_SLOT_COUNT || half>1 || !begin())return false;
    uintptr_t const target=slot_address(slot)+8U*half;
    FLASH->CR|=FLASH_CR_PG;
    /* The reference sequence requires two consecutive stores, no wait loop. */
    uint32_t const masked=__get_PRIMASK();__disable_irq();
    *(volatile uint32_t *)target=low;__ISB();
    *(volatile uint32_t *)(target+4U)=high;
    __set_PRIMASK(masked);return true;
}
static enum JournalPoll poll(void *context) {
    (void)context;
    uint32_t const status=FLASH->SR;
    if(status&FLASH_SR_BSY1)return JOURNAL_IO_BUSY;
    return status&ERRORS?JOURNAL_IO_ERROR:JOURNAL_IO_READY;
}
static void finish(void *context) {
    (void)context;FLASH->SR=ERRORS|FLASH_SR_EOP;
    FLASH->CR=(FLASH->CR&~(FLASH_CR_PG|FLASH_CR_PER|FLASH_CR_PNB))|FLASH_CR_LOCK;
}
JournalIO const *BSP_journal_io(void) {
    static JournalIO const io={NULL,read_slot,erase_page,program_half,poll,finish};return &io;
}
