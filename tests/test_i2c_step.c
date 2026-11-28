#include "i2c_step.h"
#include <assert.h>
#include <stdio.h>

int main(void) {
    StageI2c bus = {0};
    for (unsigned generation=1; generation<=30; ++generation) {
        assert(stage_i2c_begin(&bus,generation,0x3b,true,0,14));
        assert(!stage_i2c_begin(&bus,999,0,true,0,1));
        StageI2cStep a=stage_i2c_step(&bus,I2C_TX_READY,0); assert(a.flags==I2C_SEND && a.byte==0x3b);
        /* STOP can be observed with a stale transmit-ready bit. */
        unsigned const completed = I2C_STOPPED |
            (generation % 2U == 0U ? I2C_TX_READY : 0U);
        a=stage_i2c_step(&bus,completed,0); assert(a.flags==I2C_START_READ);
        for (unsigned i=0;i<14;++i) {
            a=stage_i2c_step(&bus,I2C_RX_READY|(i==13?I2C_STOPPED:0),(uint8_t)(i+generation));
            assert(a.flags==(i==13?I2C_FINISHED:0));
        }
        assert(bus.generation==generation && bus.received==14 && bus.phase==I2C_IDLE);
        for (unsigned i=0;i<14;++i) assert(bus.bytes[i]==(uint8_t)(i+generation));
        assert(stage_i2c_step(&bus,I2C_STOPPED,0).flags==0);
    }
    assert(stage_i2c_begin(&bus,31,0x6b,false,1,0));
    assert(stage_i2c_step(&bus,I2C_TX_READY,0).byte==0x6b);
    assert(stage_i2c_step(&bus,I2C_TX_READY,0).byte==1);
    assert(stage_i2c_step(&bus,I2C_STOPPED,0).flags==I2C_FINISHED);
    for (unsigned phase=0;phase<3;++phase) {
        assert(stage_i2c_begin(&bus,32+phase,0x75,true,0,1));
        if(phase>0) stage_i2c_step(&bus,I2C_TX_READY,0);
        if(phase>1) stage_i2c_step(&bus,I2C_STOPPED,0);
        assert(stage_i2c_step(&bus,I2C_NACK,0).flags==I2C_FAILED);
        assert(bus.phase==I2C_IDLE);
    }
    assert(stage_i2c_begin(&bus,40,0x3b,true,0,14));
    stage_i2c_step(&bus,I2C_TX_READY,0);stage_i2c_step(&bus,I2C_STOPPED,0);
    stage_i2c_step(&bus,I2C_RX_READY,42);
    assert(stage_i2c_step(&bus,I2C_STOPPED,0).flags==I2C_FAILED);
    assert(stage_i2c_begin(&bus,41,0x75,true,0,1));stage_i2c_cancel(&bus);
    assert(stage_i2c_step(&bus,I2C_RX_READY|I2C_STOPPED,1).flags==0);
    assert(!stage_i2c_begin(&bus,42,0,true,0,15));
    assert(stage_i2c_begin(&bus,43,0,true,0,1));
    assert(stage_i2c_step(&bus,I2C_BUS_ERROR,0).flags==I2C_FAILED);
    puts("I2C engine: 30 tagged14-byte pointer-write/STOP/read transfers, write, NACK phases, truncation, cancel/stale IRQ passed");
}
