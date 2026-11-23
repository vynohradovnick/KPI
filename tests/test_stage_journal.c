#include "main.h"
#include "stage_journal.h"

#include <assert.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>

_Alignas(uint64_t) unsigned char host_flash[16U * FLASH_PAGE_SIZE];
static bool locked = true;
static bool fail_erase;
static bool ineffective_erase;
static unsigned erase_calls;
static unsigned writes;
static unsigned fail_write_at;
static unsigned fail_prefix=4;

HAL_StatusTypeDef HAL_FLASH_Unlock(void)
{
    locked = false;
    return HAL_OK;
}

HAL_StatusTypeDef HAL_FLASH_Lock(void)
{
    locked = true;
    return HAL_OK;
}

HAL_StatusTypeDef HAL_FLASH_Program(uint32_t type, uintptr_t address, uint64_t value)
{
    assert(!locked && type == FLASH_TYPEPROGRAM_DOUBLEWORD);
    const uintptr_t offset = address - FLASH_BASE;
    assert(offset >= 14U * FLASH_PAGE_SIZE && offset + 8U <= sizeof host_flash);
    assert((offset % 8U) == 0);
    unsigned char bytes[8];
    memcpy(bytes, &value, sizeof bytes);
    if (++writes == fail_write_at) {
        /* The second doubleword was partially programmed, so the CRC is absent. */
        for (unsigned i = 0; i < fail_prefix; ++i) {
            host_flash[offset + i] &= bytes[i];
        }
        return HAL_ERROR;
    }
    for (unsigned i = 0; i < 8U; ++i) {
        assert(host_flash[offset + i] == 0xffU);
        host_flash[offset + i] &= bytes[i];
    }
    return HAL_OK;
}

HAL_StatusTypeDef HAL_FLASHEx_Erase(FLASH_EraseInitTypeDef *erase, uint32_t *failed)
{
    ++erase_calls;
    assert(!locked && erase->TypeErase == FLASH_TYPEERASE_PAGES);
    assert((erase->Page == 14U || erase->Page == 15U) && erase->NbPages == 1U);
    if (fail_erase) {
        *failed = erase->Page;
        return HAL_ERROR;
    }
    if (!ineffective_erase) memset(host_flash + erase->Page * FLASH_PAGE_SIZE, 0xff, FLASH_PAGE_SIZE);
    *failed = UINT32_MAX;
    return HAL_OK;
}

int main(int argc, char **argv)
{
    StageRecord record;
    memset(host_flash, 0xff, sizeof host_flash);
    stage_journal_init();
    if (argc == 3 && (strcmp(argv[1], "--seed-image") == 0 ||
                     strcmp(argv[1], "--seed-image-128") == 0 ||
                     strcmp(argv[1], "--seed-image-256") == 0)) {
        unsigned count=strcmp(argv[1],"--seed-image-128")==0?128U:
                       strcmp(argv[1],"--seed-image-256")==0?256U:200U;
        for (unsigned i=1;i<=count;++i) {
            assert(stage_journal_append(i*100U,(enum StageEvent)(1U+(i-1U)%6U)));
        }
        assert(stage_journal_latest()==count);
        for (unsigned i=1;i<=count;++i) {
            assert(stage_journal_read(i,&record));
            assert(record.number==i && record.uptime_ms==i*100U && record.event==1U+(i-1U)%6U);
        }
        FILE *image=fopen(argv[2],"wb");
        assert(image);
        assert(fwrite(host_flash+14U*FLASH_PAGE_SIZE,1,2U*FLASH_PAGE_SIZE,image)==2U*FLASH_PAGE_SIZE);
        assert(fclose(image)==0);
        printf("Exported %u-record journal test precondition; actual writer and CRC readback verified on host\n",count);
        return 0;
    }
    assert(argc==1);
    assert(stage_journal_latest() == 0);
    assert(stage_journal_append(1000, STAGE_SHOW));
    fail_write_at = writes + 2U;
    assert(!stage_journal_append(2000, STAGE_MOVE));
    assert(locked);
    assert(stage_journal_latest() == 1U);
    assert(stage_journal_read(1, &record) && record.uptime_ms == 1000 && record.event == STAGE_SHOW);
    assert(!stage_journal_read(2, &record));
    assert(stage_journal_append(2100, STAGE_WAIT));
    assert(stage_journal_read(2, &record) && record.uptime_ms == 2100 && record.event == STAGE_WAIT);
    puts("partial doubleword rejected; prior record retained; next append succeeds");
    for (unsigned i = 3; i <= 255; ++i) {
        assert(stage_journal_append(i * 100U, STAGE_SHOW));
    }
    assert(stage_journal_latest() == 255);
    fail_erase = true;
    assert(!stage_journal_append(25600, STAGE_WAIT));
    assert(locked && stage_journal_latest() == 255);
    assert(stage_journal_read(1, &record));
    fail_erase = false;
    assert(stage_journal_append(25600, STAGE_WAIT));
    assert(stage_journal_latest() == 256);
    assert(stage_journal_read(256, &record) && record.uptime_ms == 25600);
    assert(!stage_journal_read(1, &record));
    assert(stage_journal_read(130, &record));
    puts("erase failure leaves current history readable; rollover erases only the older page");
    for (unsigned cut=0;cut<=16;++cut) {
        memset(host_flash,0xff,sizeof host_flash);
        stage_journal_init();
        fail_write_at=0;
        assert(stage_journal_append(1000,STAGE_SHOW));
        fail_prefix=cut<=8?cut:cut-8;
        fail_write_at=writes+(cut<=8?1:2);
        assert(!stage_journal_append(2000,STAGE_MOVE));
        assert(stage_journal_latest()==(cut==16?2U:1U));
        assert(stage_journal_read(1,&record) && record.uptime_ms==1000);
        fail_write_at=0;
        assert(stage_journal_append(3000,STAGE_WAIT));
        assert(stage_journal_read(cut==16?3U:2U,&record) && record.uptime_ms==3000);
    }
    puts("17 cut boundaries: prior record retained; incomplete CRC rejected; completed record accepted; append recovered");
    memset(host_flash,0xff,sizeof host_flash);
    stage_journal_init();
    for (unsigned n=1;n<=256;++n) assert(stage_journal_append(n*100U,STAGE_SHOW));
    ineffective_erase=true;
    unsigned before=erase_calls;
    assert(!stage_journal_append(25700,STAGE_WAIT));
    StageJournalDiagnostics diag=stage_journal_diagnostics();
    assert(diag.blocked && diag.erase_verify_failures==1 && diag.last_uncleared_slots==128);
    assert(stage_journal_latest()==256);
    for (unsigned n=1;n<=256;++n) assert(stage_journal_read(n,&record) && record.uptime_ms==n*100U);
    assert(!stage_journal_append(25800,STAGE_WAIT) && erase_calls==before+1);
    ineffective_erase=false;
    stage_journal_init();
    assert(stage_journal_append(25700,STAGE_WAIT));
    assert(stage_journal_latest()==257 && !stage_journal_read(1,&record));
    puts("HAL_OK without actual erase detected; all256prior records retained; repeated writes blocked; reinitialization recovers after media repair");
    return 0;
}
