#ifndef STAGE_I2C_STEP_H
#define STAGE_I2C_STEP_H
#include <stdbool.h>
#include <stdint.h>

enum StageI2cPhase { I2C_IDLE, I2C_REGISTER, I2C_RESTART, I2C_WRITE, I2C_READ, I2C_STOP };
enum StageI2cFlag { I2C_TX_READY=1, I2C_RX_READY=2, I2C_STOPPED=8, I2C_NACK=16, I2C_BUS_ERROR=32 };
enum StageI2cAction { I2C_SEND=1, I2C_START_READ=2, I2C_FINISHED=4, I2C_FAILED=8 };
typedef struct {
    enum StageI2cPhase phase;
    uint32_t generation;
    uint8_t reg, value, length, received;
    uint8_t bytes[14];
    bool reading;
} StageI2c;
typedef struct { unsigned flags; uint8_t byte; } StageI2cStep;
bool stage_i2c_begin(StageI2c *bus, uint32_t generation, uint8_t reg, bool reading, uint8_t value, uint8_t length);
StageI2cStep stage_i2c_step(StageI2c *bus, unsigned flags, uint8_t received);
void stage_i2c_cancel(StageI2c *bus);
#endif
