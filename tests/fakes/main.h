#ifndef STAGECUE_HOST_FLASH_H
#define STAGECUE_HOST_FLASH_H

#include <stdint.h>

#define FLASH_PAGE_SIZE 2048U
#define FLASH_TYPEERASE_PAGES 1U
#define FLASH_TYPEPROGRAM_DOUBLEWORD 2U
#define FLASH_BASE ((uintptr_t)host_flash)

extern unsigned char host_flash[16U * FLASH_PAGE_SIZE];

typedef enum { HAL_OK, HAL_ERROR } HAL_StatusTypeDef;

typedef struct {
    uint32_t TypeErase;
    uint32_t Page;
    uint32_t NbPages;
} FLASH_EraseInitTypeDef;

HAL_StatusTypeDef HAL_FLASH_Unlock(void);
HAL_StatusTypeDef HAL_FLASH_Lock(void);
HAL_StatusTypeDef HAL_FLASH_Program(uint32_t type, uintptr_t address, uint64_t value);
HAL_StatusTypeDef HAL_FLASHEx_Erase(FLASH_EraseInitTypeDef *erase, uint32_t *failed);

#endif
