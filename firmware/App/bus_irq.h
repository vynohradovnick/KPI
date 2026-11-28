#ifndef STAGE_BUS_IRQ_H
#define STAGE_BUS_IRQ_H
#include <stdbool.h>
#include <stdint.h>
bool BSP_bus_start(uint32_t generation, uint8_t address, uint8_t reg, bool reading, uint8_t value, uint8_t length);
void BSP_bus_abort(void);
typedef struct { uint32_t started,rejected,status,gpio,irq_count,last_irq,abort_status,phase; } StageBusInfo;
StageBusInfo BSP_bus_info(void);
/* Called synchronously in I2C1 IRQ; the recipient copies this private buffer. */
void BSP_bus_done_from_isr(uint32_t generation, uint32_t error, uint8_t const *bytes, uint8_t length);
#endif
