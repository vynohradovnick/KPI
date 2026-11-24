#include "stage_probe.h"
#include "stage_inputs.h"
#include "stage_bus.h"
#include "stage_journal.h"
#include "FreeRTOS.h"
#include "task.h"
#include "queue.h"
#include "semphr.h"
#include <stdio.h>
#include <malloc.h>
#include <string.h>

#define MPU_ADDRESS 0x68U
#define PIR_PIN GPIO_PIN_8
#define ADC_MARK GPIO_PIN_1

typedef struct {
    bool ready;
    uint8_t who;
    int32_t accel[3];
    int32_t gyro[3];
    uint32_t errors;
} StageImu;

static ADC_HandleTypeDef adc;

static bool adc_setup(void)
{
    __HAL_RCC_ADC_CLK_ENABLE();
    GPIO_InitTypeDef input = {
        .Pin = GPIO_PIN_0, .Mode = GPIO_MODE_ANALOG, .Pull = GPIO_NOPULL
    };
    HAL_GPIO_Init(GPIOA, &input);
    adc.Instance = ADC1;
    adc.Init.ClockPrescaler = ADC_CLOCK_SYNC_PCLK_DIV4;
    adc.Init.Resolution = ADC_RESOLUTION_12B;
    adc.Init.DataAlign = ADC_DATAALIGN_RIGHT;
    adc.Init.ScanConvMode = ADC_SCAN_DISABLE;
    adc.Init.EOCSelection = ADC_EOC_SINGLE_CONV;
    adc.Init.NbrOfConversion = 1;
    adc.Init.ExternalTrigConv = ADC_SOFTWARE_START;
    adc.Init.ExternalTrigConvEdge = ADC_EXTERNALTRIGCONVEDGE_NONE;
    adc.Init.Overrun = ADC_OVR_DATA_PRESERVED;
    adc.Init.SamplingTimeCommon1 = ADC_SAMPLETIME_79CYCLES_5;
    adc.Init.TriggerFrequencyMode = ADC_TRIGGER_FREQ_HIGH;
    ADC_ChannelConfTypeDef channel = {
        .Channel = ADC_CHANNEL_0, .Rank = ADC_REGULAR_RANK_1,
        .SamplingTime = ADC_SAMPLINGTIME_COMMON_1
    };
    return HAL_ADC_Init(&adc) == HAL_OK &&
           HAL_ADCEx_Calibration_Start(&adc) == HAL_OK &&
           HAL_ADC_ConfigChannel(&adc, &channel) == HAL_OK;
}

static bool adc_read(uint16_t *raw)
{
    HAL_GPIO_WritePin(GPIOA, ADC_MARK, GPIO_PIN_SET);
    bool ok = HAL_ADC_Start(&adc) == HAL_OK;
    if (ok) {
        ok = HAL_ADC_PollForConversion(&adc, 2U) == HAL_OK;
        if (ok) {
            *raw = (uint16_t)HAL_ADC_GetValue(&adc);
        }
        (void)HAL_ADC_Stop(&adc);
    }
    HAL_GPIO_WritePin(GPIOA, ADC_MARK, GPIO_PIN_RESET);
    return ok;
}

static bool imu_read(StageImu *imu, uint8_t address)
{
    if (!imu->ready) {
        uint8_t who = 0;
        if (!stage_bus_read(address, 0x75U, &who, 1U) ||
            who != 0x68U ||
            !stage_bus_write(address, 0x6BU, 1U)) {
            return false;
        }
        imu->who = who;
        imu->ready = true;
    }
    uint8_t frame[14];
    if (!stage_bus_read(address, 0x3BU, frame, sizeof frame)) {
        imu->ready = false;
        return false;
    }
    for (unsigned i = 0; i < 3U; ++i) {
        imu->accel[i] = stage_accel_mg(&frame[2U * i]);
        imu->gyro[i] = stage_gyro_mdps(&frame[8U + 2U * i]);
    }
    return true;
}

typedef enum { WAITING, SHOWING, MOVING, SETTLING } StageMode;
typedef enum { MSG_LIGHT, MSG_IMU, MSG_MOVE, MSG_FAULT } MessageKind;
typedef struct {
    MessageKind kind;
    uint32_t time;
    uint32_t value;
    StageImu imu;
} Message;
typedef struct { uint32_t time; enum StageEvent event; } JournalJob;
typedef struct { uint32_t time, event, stored; } JournalResult;
typedef struct {
    uint32_t target, count, missed, late_max, previous, jitter_max;
    uint32_t work_min, work_max, work_sum, invalid;
} Metric;
typedef struct {
    StageMode mode;
    StageLight light;
    StageMotion motion;
    StageImu imu;
    uint32_t end_ms, show_ms, mount_streak;
    uint16_t light_raw, light_median;
    bool mount;
} Desk;

static const char *const mode_name[] = {"wait", "show", "move", "settling"};
static Desk desk;
static QueueHandle_t inbox, journal_jobs, journal_results;
static SemaphoreHandle_t journal_mutex;
static TaskHandle_t tasks[5];
static Metric metrics[3];
static volatile uint8_t serial_rx[256];
static volatile uint8_t serial_write, serial_read;
static volatile uint32_t serial_drops, serial_ore, message_drops;
static volatile uint32_t storage_errors, journal_drops, result_drops;
static volatile bool serial_gap, fixture_fault;
static volatile uint32_t move_reply;
static volatile bool move_accepted;
static bool adc_ready;
static volatile uint32_t switches, idle_loops;
static uint32_t started_ms;
volatile unsigned stage_scheduler_running;
static volatile uint16_t irq_at;
extern uint8_t _estack;
extern uint32_t _Min_Stack_Size;

static uint16_t micros(void) { return (uint16_t)TIM3->CNT; }
static bool due(uint32_t now, uint32_t target) { return (int32_t)(now-target) >= 0; }
uint32_t stage_runtime(void) { return HAL_GetTick(); }
void stage_tick_pin(unsigned high) { GPIOB->BSRR = high ? GPIO_PIN_0 : (GPIO_PIN_0 << 16); }
void stage_trace(void *task)
{
    unsigned id = 0;
    for (unsigned i=0; i<5; ++i) if (tasks[i] == task) id=i+1;
    const uint32_t mask = GPIO_PIN_4 | GPIO_PIN_9 | GPIO_PIN_10;
    const uint32_t bits = ((id&1U) ? GPIO_PIN_4:0) |
        ((id&2U) ? GPIO_PIN_9:0) | ((id&4U) ? GPIO_PIN_10:0);
    GPIOA->BSRR = ((mask & ~bits)<<16) | bits;
    ++switches;
}
void vApplicationIdleHook(void) { ++idle_loops; }
static void fatal(const char *text)
{
    __disable_irq();
    while (*text) {
        while (!(USART2->ISR & USART_ISR_TXE_TXFNF)) {}
        USART2->TDR = (uint8_t)*text++;
    }
    for (;;) {}
}
void stage_assert(const char *file, int line) { (void)file; (void)line; fatal("FATAL assert\r\n"); }
void vApplicationStackOverflowHook(TaskHandle_t task, char *name)
{ (void)task; (void)name; fatal("FATAL stack overflow\r\n"); }
void vApplicationMallocFailedHook(void) { fatal("FATAL heap exhausted\r\n"); }

void USART2_IRQHandler(void)
{
    BaseType_t woken = pdFALSE;
    GPIOA->BSRR = GPIO_PIN_11;
    irq_at=micros();
    if (USART2->ISR & USART_ISR_ORE) {
        USART2->ICR = USART_ICR_ORECF;
        ++serial_drops; ++serial_ore; serial_gap=true;
    }
    if (USART2->ISR & USART_ISR_RXNE_RXFNE) {
        uint8_t byte=(uint8_t)USART2->RDR;
        uint8_t next=serial_write+1U;
        if (next==serial_read) { ++serial_drops; serial_gap=true; }
        else { serial_rx[serial_write]=byte; serial_write=next; }
#if defined(STAGE_DIAG) && STAGE_DIAG == 7
        if (tasks[0]) vTaskNotifyGiveFromISR(tasks[0], &woken);
#else
        /* The console consumes this ring on its bounded 10 ms wait. */
#endif
    }
    GPIOA->BSRR = GPIO_PIN_11<<16;
    portYIELD_FROM_ISR(woken);
}

static void release_at(Metric *metric, uint32_t now, uint32_t period)
{
    uint32_t late=due(now,metric->target) ? now-metric->target:0;
    uint32_t skip=late/period;
    if (late>metric->late_max) metric->late_max=late;
    metric->missed+=skip;
    metric->target+=(skip+1U)*period;
    if (metric->count) {
        uint32_t dt=now-metric->previous;
        uint32_t jitter=dt>period ? dt-period:period-dt;
        if (jitter>metric->jitter_max) metric->jitter_max=jitter;
    }
    metric->previous=now; ++metric->count;
}
static void work_done(Metric *metric, uint16_t begin, uint32_t begin_ms)
{
    if (HAL_GetTick()-begin_ms>=65U) { ++metric->invalid; return; }
    uint32_t elapsed=(uint16_t)(micros()-begin);
    if (metric->count==1 || elapsed<metric->work_min) metric->work_min=elapsed;
    if (elapsed>metric->work_max) metric->work_max=elapsed;
    metric->work_sum+=elapsed;
}
static void periodic_wait(TickType_t *last, uint32_t period)
{
    TickType_t p=pdMS_TO_TICKS(period), now=xTaskGetTickCount();
    if ((TickType_t)(now-*last)>=p) *last += ((now-*last)/p)*p;
    xTaskDelayUntil(last,p);
}
static void event(uint32_t now, enum StageEvent type)
{
    JournalJob job={now,type};
    if (xQueueSend(journal_jobs,&job,0)!=pdPASS) ++journal_drops;
}
static uint32_t magnitude(int32_t value) { return value<0 ? (uint32_t)-value:(uint32_t)value; }
static bool unstable(const StageImu *imu)
{
    return magnitude(imu->accel[0])>258U || magnitude(imu->accel[1])>258U ||
        imu->accel[2]<850 || imu->accel[2]>1150 ||
        magnitude(imu->gyro[0])>40000U || magnitude(imu->gyro[1])>40000U ||
        magnitude(imu->gyro[2])>40000U;
}
static void apply_imu(const Message *message)
{
    bool was_ready=desk.imu.ready;
    desk.imu=message->imu;
    if ((was_ready || !message->value) && !desk.imu.ready) event(message->time,STAGE_IMU_LOST);
    if (!was_ready && desk.imu.ready && message->value) event(message->time,STAGE_IMU_BACK);
    if (!desk.imu.ready) { desk.mount=false; desk.mount_streak=0; return; }
    if (desk.mode==MOVING) return;
    bool candidate=desk.mode==SETTLING ? !unstable(&desk.imu):unstable(&desk.imu);
    if (!candidate) { desk.mount_streak=0; desk.mount=false; return; }
    if (desk.mount_streak<3) ++desk.mount_streak;
    if (desk.mount_streak==3 && desk.mode==SETTLING) {
        desk.mode=WAITING; desk.mount_streak=0; event(message->time,STAGE_WAIT);
    } else if (desk.mount_streak==3 && !desk.mount) {
        desk.mount=true; event(message->time,STAGE_MOUNT);
    }
}
static void control_task(void *arg)
{
    (void)arg;
    stage_scheduler_running=1;
    TickType_t last=xTaskGetTickCount();
    for (;;) {
        uint32_t now=HAL_GetTick(); uint16_t begin=micros();
        release_at(&metrics[0],now,10);
        GPIOA->BSRR=GPIO_PIN_7;
        Message message;
        for (unsigned n=0;n<8 && xQueueReceive(inbox,&message,0)==pdPASS;++n) {
            if (message.kind==MSG_LIGHT) {
                desk.light_raw=message.value;
                desk.light_median=stage_light_sample(&desk.light,desk.light_raw);
            } else if (message.kind==MSG_IMU) apply_imu(&message);
            else if (message.kind==MSG_FAULT) fixture_fault=message.value;
            else if (message.kind==MSG_MOVE) {
                bool accepted=message.value || desk.mode==MOVING;
                if (message.value) {
                    desk.mode=MOVING; desk.mount=false; desk.mount_streak=0;
                    event(now,STAGE_MOVE);
                } else if (desk.mode==MOVING) { desk.mode=SETTLING; desk.mount_streak=0; }
                move_accepted=accepted;
                move_reply=message.time;
            }
        }
        bool edge=stage_motion_sample(&desk.motion,HAL_GPIO_ReadPin(GPIOA,PIR_PIN)==GPIO_PIN_SET);
        bool begin_show=edge && desk.mode==WAITING;
        bool end_show=desk.mode==SHOWING && due(now,desk.end_ms) && !edge;
        if (begin_show) desk.show_ms=now;
        if (edge && (desk.mode==WAITING || desk.mode==SHOWING)) {
            desk.mode=SHOWING; desk.end_ms=now+15000U;
        } else if (end_show) desk.mode=WAITING;
        bool led=desk.mode==SHOWING && (!desk.light.dim || (((now-desk.show_ms)/250U)&1U)==0);
        HAL_GPIO_WritePin(Led_GPIO_Port,Led_Pin,led?GPIO_PIN_SET:GPIO_PIN_RESET);
        HAL_GPIO_WritePin(GPIOA,GPIO_PIN_12,desk.mount?GPIO_PIN_SET:GPIO_PIN_RESET);
        GPIOA->BSRR=GPIO_PIN_7<<16;
        work_done(&metrics[0],begin,now);
        if (begin_show || end_show) event(now,begin_show?STAGE_SHOW:STAGE_WAIT);
        periodic_wait(&last,10);
    }
}
static void light_task(void *arg)
{
    (void)arg; TickType_t last=xTaskGetTickCount();
    for (;;) {
        uint32_t now=HAL_GetTick(); uint16_t begin=micros(),raw;
        release_at(&metrics[1],now,50);
        if (adc_ready && adc_read(&raw)) {
            Message message={.kind=MSG_LIGHT,.time=now,.value=raw};
            if (xQueueSend(inbox,&message,0)!=pdPASS) ++message_drops;
        }
        work_done(&metrics[1],begin,now); periodic_wait(&last,50);
    }
}
static void imu_task(void *arg)
{
    (void)arg; TickType_t last=xTaskGetTickCount();
    StageImu imu={0}; uint32_t retry_at=HAL_GetTick(); bool lost=false;
    for (;;) {
        uint32_t now=HAL_GetTick(); uint16_t begin=micros();
        release_at(&metrics[2],now,20);
        if (imu.ready || due(now,retry_at)) {
            bool ok=imu_read(&imu,fixture_fault?MPU_ADDRESS+1U:MPU_ADDRESS);
            if (!ok) { imu.ready=false; retry_at=now+500U; }
            Message message={.kind=MSG_IMU,.time=now,.value=lost,.imu=imu};
            if (xQueueSend(inbox,&message,0)!=pdPASS) ++message_drops;
            lost=!ok;
        }
        work_done(&metrics[2],begin,now); periodic_wait(&last,20);
    }
}
static void logger_task(void *arg)
{
    (void)arg; JournalJob job;
    for (;;) if (xQueueReceive(journal_jobs,&job,portMAX_DELAY)==pdPASS) {
        xSemaphoreTake(journal_mutex,portMAX_DELAY);
        GPIOA->BSRR=GPIO_PIN_6;
        bool stored=stage_journal_append(job.time,job.event);
        GPIOA->BSRR=GPIO_PIN_6<<16;
        xSemaphoreGive(journal_mutex);
        if (!stored) ++storage_errors;
        JournalResult result={job.time,job.event,stored};
        if (xQueueSend(journal_results,&result,0)!=pdPASS) ++result_drops;
        xTaskNotifyGive(tasks[3]);
    }
}
static Desk snapshot(void)
{
    /* The sole desk writer has higher priority and never blocks while updating it. */
    taskENTER_CRITICAL(); Desk copy=desk; taskEXIT_CRITICAL(); return copy;
}
static void status_line(void)
{
    Desk d=snapshot();
    printf("t_ms=%lu mode=%s pir=%u adc=%u med=%u dim=%u imu=%s mount=%u "
        "a_mg=%ld,%ld,%ld log_err=%lu rx_drop=%lu\r\n",
        (unsigned long)HAL_GetTick(),mode_name[d.mode],d.motion.level,d.light_raw,d.light_median,
        d.light.dim,d.imu.ready?"ok":"stale",d.mount,(long)d.imu.accel[0],
        (long)d.imu.accel[1],(long)d.imu.accel[2],(unsigned long)storage_errors,(unsigned long)serial_drops);
}
static void task_metrics(void)
{
    const char *names[]={"pir","ldr","imu"}; Metric copy[3];
    taskENTER_CRITICAL(); memcpy(copy,metrics,sizeof copy); taskEXIT_CRITICAL();
    for (unsigned i=0;i<3;++i) {
        Metric *m=&copy[i];
        printf("task=%s n=%lu miss=%lu late_max_ms=%lu work_max_us=%lu\r\n",names[i],
            (unsigned long)m->count,(unsigned long)m->missed,(unsigned long)m->late_max,(unsigned long)m->work_max);
        printf("detail=%s min_us=%lu avg_us=%lu jitter_max_ms=%lu invalid=%lu\r\n",names[i],
            (unsigned long)m->work_min,(unsigned long)(m->count?m->work_sum/m->count:0),
            (unsigned long)m->jitter_max,(unsigned long)m->invalid);
    }
    printf("drops inbox=%lu journal=%lu result=%lu ore=%lu\r\n",(unsigned long)message_drops,
        (unsigned long)journal_drops,(unsigned long)result_drops,(unsigned long)serial_ore);
    xSemaphoreTake(journal_mutex,portMAX_DELAY);
    StageJournalDiagnostics j=stage_journal_diagnostics();
    xSemaphoreGive(journal_mutex);
    printf("JOURNAL erases=%lu erase_verify_failures=%lu uncleared_slots=%lu page=%lu blocked=%u\r\n",
        (unsigned long)j.erase_calls,(unsigned long)j.erase_verify_failures,
        (unsigned long)j.last_uncleared_slots,(unsigned long)j.last_page,(unsigned)j.blocked);
}
static void os_metrics(void)
{
    static TaskStatus_t states[7]; uint32_t total=0;
    unsigned n=uxTaskGetSystemState(states,7,&total);
    for (unsigned i=0;i<n;++i) printf("OS task=%s runtime_ms=%lu total_ms=%lu free_min_words=%u prio=%u\r\n",
        states[i].pcTaskName,(unsigned long)states[i].ulRunTimeCounter,(unsigned long)total,
        (unsigned)states[i].usStackHighWaterMark,(unsigned)states[i].uxCurrentPriority);
    struct mallinfo memory=mallinfo();
    uint32_t *p=(uint32_t *)((uintptr_t)&_estack-(uintptr_t)&_Min_Stack_Size);
    while ((uintptr_t)p<(uintptr_t)&_estack && *p==0xdeadbeefU) ++p;
    printf("HEAP free=%u min_ever_free=%u total=%u c_arena=%u c_used=%u msp_used=%u switches=%lu idle_loops=%lu elapsed_ms=%lu\r\n",
        (unsigned)xPortGetFreeHeapSize(),(unsigned)xPortGetMinimumEverFreeHeapSize(),(unsigned)configTOTAL_HEAP_SIZE,
        (unsigned)memory.arena,(unsigned)memory.uordblks,(unsigned)((uintptr_t)&_estack-(uintptr_t)p),
        (unsigned long)switches,(unsigned long)idle_loops,(unsigned long)(HAL_GetTick()-started_ms));
}
static uint32_t journal_cursor,journal_stop;
static uint32_t move_request;
static void command(const char *line)
{
    Message message={.time=HAL_GetTick()};
    if (!strcmp(line,"status")) status_line();
    else if (!strcmp(line,"metrics")) task_metrics();
    else if (!strcmp(line,"tasks") || !strcmp(line,"heap")) os_metrics();
    else if (!strcmp(line,"reset")) NVIC_SystemReset();
    else if (!strcmp(line,"log")) {
        xSemaphoreTake(journal_mutex,portMAX_DELAY); journal_stop=stage_journal_latest(); xSemaphoreGive(journal_mutex);
        journal_cursor=journal_stop>255U?journal_stop-255U:1U;
        GPIOB->BSRR=GPIO_PIN_3;
        printf("log begin last=%lu\r\n",(unsigned long)journal_stop);
    } else if (!strcmp(line,"move on") || !strcmp(line,"move off")) {
        message.kind=MSG_MOVE; message.value=!strcmp(line,"move on");
        message.time=++move_request;
        if (xQueueSend(inbox,&message,0)!=pdPASS) { ++message_drops; puts("ERR busy\r"); }
        else {
            /* One console serializes commands; cue alone validates and changes mode. */
            uint32_t deadline=HAL_GetTick()+100U;
            while (move_reply!=message.time && !due(HAL_GetTick(),deadline)) vTaskDelay(1);
            if (move_reply!=message.time) puts("ERR busy\r");
            else if (!move_accepted) puts("ERR command\r");
            else if (!message.value) puts("OK settling\r");
        }
    } else if (!strcmp(line,"i2c fault") || !strcmp(line,"i2c restore")) {
        message.kind=MSG_FAULT; message.value=!strcmp(line,"i2c fault");
        if (xQueueSend(inbox,&message,0)!=pdPASS) { ++message_drops; puts("ERR busy\r"); }
        else puts(message.value?"OK fixture 0x69\r":"OK fixture 0x68\r");
    } else puts("ERR command\r");
}
static void io_task(void *arg)
{
    (void)arg; char line[32]; unsigned used=0; bool discard=false;
    uint32_t report_at=HAL_GetTick(); JournalResult result;
    xSemaphoreTake(journal_mutex,portMAX_DELAY);
    uint32_t boot_last=stage_journal_latest();
    xSemaphoreGive(journal_mutex);
    printf("StageCue lab4 | ADC=%s | log_last=%lu | FreeRTOS=11.1.0 tick=%u\r\n",adc_ready?"ok":"init-error",
        (unsigned long)boot_last,(unsigned)configTICK_RATE_HZ);
    for (;;) {
        /* Only this task calls libc formatting or transmits UART. */
        while (xQueueReceive(journal_results,&result,0)==pdPASS)
            printf("event=%lu t_ms=%lu stored=%lu\r\n",(unsigned long)result.event,(unsigned long)result.time,(unsigned long)result.stored);
        if (serial_gap) {
            taskENTER_CRITICAL(); serial_gap=false; serial_read=serial_write; taskEXIT_CRITICAL(); used=0; discard=true;
        }
        for (unsigned budget=0; budget<64 && serial_read!=serial_write; ++budget) {
            char c=(char)serial_rx[serial_read]; ++serial_read;
            if (c=='\r' || c=='\n') {
                if (discard) puts("ERR line\r");
                else if (used) { line[used]='\0'; command(line); }
                used=0; discard=false;
            } else if (c<' ' || c>'~' || used==sizeof line-1) discard=true;
            else if (!discard) line[used++]=c;
        }
        if (journal_cursor) {
            if (journal_cursor>journal_stop) {
                journal_cursor=0; puts("log end\r"); GPIOB->BSRR=GPIO_PIN_3<<16;
            }
            else {
                StageRecord record;
                xSemaphoreTake(journal_mutex,portMAX_DELAY);
                bool ok=stage_journal_read(journal_cursor++,&record);
                xSemaphoreGive(journal_mutex);
                if (ok) printf("log n=%lu t_ms=%lu event=%lu\r\n",(unsigned long)record.number,
                    (unsigned long)record.uptime_ms,(unsigned long)record.event);
            }
        }
        uint32_t now=HAL_GetTick();
        if (due(now,report_at)) { report_at+=5000U; status_line(); }
        if (serial_read==serial_write && !journal_cursor) ulTaskNotifyTake(pdTRUE,pdMS_TO_TICKS(10));
        else vTaskDelay(1);
    }
}

#ifdef STAGE_DIAG
#include "stage_osbench.inc"
#endif

void stage_rtos_run(I2C_HandleTypeDef *bus, UART_HandleTypeDef *uart)
{
    GPIO_InitTypeDef gpio={.Pin=PIR_PIN,.Mode=GPIO_MODE_INPUT,.Pull=GPIO_PULLDOWN};
    HAL_GPIO_Init(GPIOA,&gpio);
    gpio.Pin=ADC_MARK|GPIO_PIN_11|GPIO_PIN_4|GPIO_PIN_6|GPIO_PIN_7|GPIO_PIN_9|GPIO_PIN_10|GPIO_PIN_12;
    gpio.Mode=GPIO_MODE_OUTPUT_PP; gpio.Pull=GPIO_NOPULL; HAL_GPIO_Init(GPIOA,&gpio);
    gpio.Pin=GPIO_PIN_0|GPIO_PIN_3; HAL_GPIO_Init(GPIOB,&gpio);
    (void)HAL_I2C_DeInit(bus); stage_bus_init(); adc_ready=adc_setup();
    __HAL_RCC_TIM3_CLK_ENABLE(); TIM3->PSC=SystemCoreClock/1000000U-1U;
    TIM3->ARR=0xffffU; TIM3->EGR=TIM_EGR_UG; TIM3->CR1=TIM_CR1_CEN;
    setvbuf(stdout,NULL,_IONBF,0);
#ifdef STAGE_DIAG
    stage_osbench_start(uart);
    return;
#endif
    stage_journal_init();
    inbox=xQueueCreate(8,sizeof(Message)); journal_jobs=xQueueCreate(16,sizeof(JournalJob));
    journal_results=xQueueCreate(16,sizeof(JournalResult)); journal_mutex=xSemaphoreCreateMutex();
    configASSERT(inbox && journal_jobs && journal_results && journal_mutex);
    started_ms=HAL_GetTick();
    for (unsigned i=0;i<3;++i) metrics[i].target=started_ms;
    configASSERT(xTaskCreate(control_task,"cue",256,0,4,&tasks[0])==pdPASS);
    configASSERT(xTaskCreate(light_task,"light",160,0,3,&tasks[1])==pdPASS);
    configASSERT(xTaskCreate(imu_task,"imu",256,0,2,&tasks[2])==pdPASS);
    configASSERT(xTaskCreate(io_task,"console",512,0,1,&tasks[3])==pdPASS);
    configASSERT(xTaskCreate(logger_task,"journal",192,0,1,&tasks[4])==pdPASS);
    HAL_NVIC_SetPriority(USART2_IRQn,2U,0U); HAL_NVIC_EnableIRQ(USART2_IRQn);
    __HAL_UART_ENABLE_IT(uart,UART_IT_RXNE);
    vTaskStartScheduler(); fatal("FATAL scheduler returned\r\n");
}

