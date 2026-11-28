#ifndef STAGE_PRODUCT_H
#define STAGE_PRODUCT_H
#include "app.h"
#include "journal_store.h"
enum ProductSignals {
    PRODUCT_IMU_SIG=IMU_FAULT_SIG+1, PRODUCT_MOVE_SIG, PRODUCT_STATUS_SIG,
    PRODUCT_REPLY_SIG, PRODUCT_METRICS_SIG, PRODUCT_METRIC_SIG,
    JOURNAL_REQUEST_SIG, JOURNAL_RESULT_SIG, JOURNAL_STEP_SIG, CONSOLE_REPORT_SIG
};
enum CueMode { CUE_WAIT, CUE_SHOW, CUE_MOVE, CUE_SETTLING };
enum JournalOperation { JOURNAL_APPEND, JOURNAL_READ, JOURNAL_INFO };
typedef struct { QEvt super; uint32_t cookie; uint8_t on; } MoveEvt;
typedef struct {
    QEvt super; uint32_t time_ms,log_errors,cookie;
    int32_t accel[3]; uint16_t raw,median;
    uint8_t mode,pir,dim,mount,ready,accepted;
} StatusEvt;
typedef struct {
    QEvt super; uint32_t cookie,time_ms,number; uint8_t operation,event;
} JournalEvt;
typedef struct {
    QEvt super; StageRecord record;
    uint32_t cookie,latest,errors,erases,verify_failures,uncleared,page;
    uint8_t operation,ok,blocked;
} JournalResultEvt;
typedef struct {
    uint32_t count,missed,late_max,jitter_max,work_min,work_max,work_sum;
    uint32_t expected,previous,invalid;
} AppMetric;
typedef struct {QEvt super; AppMetric metric;uint8_t owner;} MetricEvt;
extern QActive * const AO_Journal;
void Journal_ctor(void);
JournalIO const *BSP_journal_io(void);
void BSP_mount(bool on);
void BSP_journal_mark(bool on);
void BSP_log_mark(bool on);
void BSP_reset(void);
void BSP_tx_request(void);
uint32_t BSP_rx_drops(void);
uint16_t BSP_us(void);
size_t BSP_qstat(char *dst,size_t capacity);
void Product_metric_begin(AppMetric *m,uint32_t period);
void Product_metric_end(AppMetric *m,uint16_t start);
void Product_metric_reply(AppMetric const *m,uint8_t owner,QActive const *sender);
void Product_broadcast(QEvt const *e,QActive const *sender);
#endif
