#ifndef STAGE_QP_APP_H
#define STAGE_QP_APP_H
#include "qpc.h"
#include <stddef.h>
#include <stdint.h>

enum StageSignals {
    LIGHT_SAMPLE_SIG = Q_USER_SIG,
    PIR_EDGE_SIG, CUE_TICK_SIG, PIR_CONFIRMED_SIG, SHOW_END_SIG,
    ADC_TICK_SIG, ADC_DONE_SIG, ADC_TIMEOUT_SIG,
    CONSOLE_TX_SIG, CONSOLE_NOTE_SIG, CONSOLE_BOOT_SIG, CONSOLE_LINE_SIG,
    IMU_TICK_SIG, BUS_DONE_SIG, BUS_TIMEOUT_SIG, IMU_RETRY_SIG, CONSOLE_IMU_SIG,
    IMU_FAULT_SIG
};
typedef struct {
    QEvt super;
    uint32_t time_ms;
    uint32_t sequence;
    uint16_t raw;
    uint16_t median;
    uint8_t dim;
} SampleEvt;
typedef struct { QEvt super; char text[64]; } LineEvt;
typedef struct { QEvt super; uint32_t time_ms; uint8_t high; } PirEvt;
typedef struct {
    QEvt super; uint32_t generation,error; uint8_t length,bytes[14];
} BusEvt;
typedef struct {
    QEvt super; uint32_t time_ms,errors; int32_t accel[3],gyro[3]; uint8_t ready,who;
    uint32_t bus_started,bus_rejected,bus_status,bus_gpio;
} ImuEvt;
typedef struct { QEvt super; uint8_t address; } FaultEvt;
extern QActive * const AO_Cue;
extern QActive * const AO_Light;
extern QActive * const AO_Console;
#ifdef STAGE_QP_IMU
extern QActive * const AO_Imu;
void Imu_ctor(void);
#endif
void Stage_ctor(void);
void BSP_init(void);
void BSP_start(void);
bool BSP_pir(void);
void BSP_led(bool on);
uint32_t BSP_now(void);
bool BSP_adc_start(void);
void BSP_adc_abort(void);
bool BSP_tx_byte(uint8_t byte);
size_t BSP_tasks(char *dst, size_t capacity);
void BSP_work(unsigned code);
void BSP_confirm(void);
#endif
