#ifndef STAGE_PROBE_H
#define STAGE_PROBE_H

#include "main.h"

void stage_rtos_run(I2C_HandleTypeDef *bus, UART_HandleTypeDef *uart);

void stage_probe_run(I2C_HandleTypeDef *bus, UART_HandleTypeDef *uart);

#endif
