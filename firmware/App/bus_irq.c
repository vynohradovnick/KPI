#include "main.h"
#include "bus_irq.h"
#include "i2c_step.h"

static StageI2c bus;
static uint8_t slave;
static StageBusInfo info;
#define IRQ_MASK (I2C_CR1_TXIE|I2C_CR1_RXIE|I2C_CR1_STOPIE|I2C_CR1_NACKIE|I2C_CR1_ERRIE)
#define CLEAR_FLAGS (I2C_ICR_STOPCF|I2C_ICR_NACKCF|I2C_ICR_BERRCF|I2C_ICR_ARLOCF|I2C_ICR_OVRCF)

bool BSP_bus_start(uint32_t generation, uint8_t address, uint8_t reg, bool reading, uint8_t value, uint8_t length) {
    uint32_t const masked=__get_PRIMASK();
    __disable_irq();
    bool ok=false;
    info.status=I2C1->ISR;info.gpio=GPIOB->IDR;
    if (!(I2C1->ISR&I2C_ISR_BUSY) &&
        stage_i2c_begin(&bus,generation,reg,reading,value,length)) {
        slave=address;
        I2C1->ICR=CLEAR_FLAGS;
        I2C1->CR1=(I2C1->CR1&~IRQ_MASK)|I2C_CR1_PE|I2C_CR1_TXIE|
            I2C_CR1_STOPIE|I2C_CR1_NACKIE|I2C_CR1_ERRIE;
        I2C1->CR2=((uint32_t)address<<1)|((uint32_t)(reading?1U:2U)<<I2C_CR2_NBYTES_Pos)|
            I2C_CR2_START|I2C_CR2_AUTOEND;
        ok=true;
        ++info.started;
    }
    if(!ok)++info.rejected;
    __set_PRIMASK(masked);
    return ok;
}
StageBusInfo BSP_bus_info(void) {
    uint32_t const masked=__get_PRIMASK();__disable_irq();
    StageBusInfo const copy=info;__set_PRIMASK(masked);return copy;
}
void BSP_bus_abort(void) {
    uint32_t const masked=__get_PRIMASK();
    __disable_irq();
    info.abort_status=I2C1->ISR;info.phase=bus.phase;
    I2C1->CR1 &= ~(IRQ_MASK|I2C_CR1_PE);
    I2C1->CR2=0U;
    I2C1->ICR=CLEAR_FLAGS;
    stage_i2c_cancel(&bus);
    I2C1->CR1 |= I2C_CR1_PE;
    __set_PRIMASK(masked);
}
void I2C1_IRQHandler(void) {
    uint32_t const status=I2C1->ISR;
    ++info.irq_count;info.last_irq=status;
    unsigned flags=0U;
    if((I2C1->CR1&I2C_CR1_TXIE) && (status&I2C_ISR_TXIS)) flags|=I2C_TX_READY;
    if(status&I2C_ISR_RXNE) flags|=I2C_RX_READY;
    if(status&I2C_ISR_STOPF) flags|=I2C_STOPPED;
    if(status&I2C_ISR_NACKF) flags|=I2C_NACK;
    if(status&(I2C_ISR_BERR|I2C_ISR_ARLO|I2C_ISR_OVR)) flags|=I2C_BUS_ERROR;
    uint8_t const received=(status&I2C_ISR_RXNE)?(uint8_t)I2C1->RXDR:0U;
    StageI2cStep const action=stage_i2c_step(&bus,flags,received);
    if(action.flags&I2C_SEND) {
        I2C1->TXDR=action.byte;
        if(bus.phase==I2C_RESTART || bus.phase==I2C_STOP) I2C1->CR1&=~I2C_CR1_TXIE;
    }
    if(action.flags&I2C_START_READ) {
        I2C1->ICR=I2C_ICR_STOPCF;
        I2C1->CR1|=I2C_CR1_RXIE;
        I2C1->CR2=((uint32_t)slave<<1)|((uint32_t)bus.length<<I2C_CR2_NBYTES_Pos)|
            I2C_CR2_RD_WRN|I2C_CR2_START|I2C_CR2_AUTOEND;
    }
    if(action.flags&(I2C_FINISHED|I2C_FAILED)) {
        I2C1->CR1 &= ~IRQ_MASK;
        I2C1->ICR=CLEAR_FLAGS;
        if(action.flags&I2C_FAILED) I2C1->CR2 |= I2C_CR2_STOP;
        BSP_bus_done_from_isr(bus.generation,(action.flags&I2C_FAILED)?status:0U,bus.bytes,bus.received);
    }
}
