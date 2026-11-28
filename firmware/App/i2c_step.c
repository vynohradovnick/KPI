#include "i2c_step.h"

bool stage_i2c_begin(StageI2c *bus, uint32_t generation, uint8_t reg, bool reading, uint8_t value, uint8_t length) {
    if (bus->phase != I2C_IDLE || (reading && (length == 0 || length > sizeof(bus->bytes)))) return false;
    bus->generation = generation;
    bus->reg = reg; bus->value = value; bus->reading = reading;
    bus->length = reading ? length : 0;
    bus->received = 0; bus->phase = I2C_REGISTER;
    return true;
}
StageI2cStep stage_i2c_step(StageI2c *bus, unsigned flags, uint8_t received) {
    StageI2cStep action = {0, 0};
    if (bus->phase == I2C_IDLE) return action;
    if (flags & (I2C_NACK | I2C_BUS_ERROR)) {
        bus->phase = I2C_IDLE; action.flags = I2C_FAILED; return action;
    }
    if ((flags & I2C_STOPPED) && bus->phase == I2C_RESTART) {
        /* The register-pointer write has ended; start a separate read. */
        bus->phase = I2C_READ;
        action.flags = I2C_START_READ;
        return action;
    }
    if (flags & I2C_TX_READY) {
        if (bus->phase == I2C_REGISTER) {
            action.flags |= I2C_SEND; action.byte = bus->reg;
            bus->phase = bus->reading ? I2C_RESTART : I2C_WRITE;
        } else if (bus->phase == I2C_WRITE) {
            action.flags |= I2C_SEND; action.byte = bus->value; bus->phase = I2C_STOP;
        } else { bus->phase = I2C_IDLE; action.flags = I2C_FAILED; return action; }
    }
    if (flags & I2C_RX_READY) {
        if (bus->phase != I2C_READ || bus->received >= bus->length) {
            bus->phase = I2C_IDLE; action.flags = I2C_FAILED; return action;
        }
        bus->bytes[bus->received++] = received;
    }
    if (flags & I2C_STOPPED) {
        bool complete = bus->reading ? bus->received == bus->length && bus->phase == I2C_READ : bus->phase == I2C_STOP;
        bus->phase = I2C_IDLE; action.flags |= complete ? I2C_FINISHED : I2C_FAILED;
    }
    return action;
}
void stage_i2c_cancel(StageI2c *bus) { bus->phase = I2C_IDLE; }
