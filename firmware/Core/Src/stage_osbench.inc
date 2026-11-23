/* Standalone diagnostics use the same kernel, clock and GPIO task codes. */
#ifndef STAGE_STACK_WORDS
#define STAGE_STACK_WORDS 256
#endif
static SemaphoreHandle_t bench_gate;
static TaskHandle_t bench_low,bench_high,bench_mid,bench_report;
static volatile uint32_t bench_round,bench_wait[32],bench_low_runs,bench_mid_runs;
static volatile uint32_t bench_mode,bench_start,bench_elapsed;
static void bench_busy(uint32_t ms)
{
    uint32_t start=HAL_GetTick();
    while (HAL_GetTick()-start<ms) __asm volatile("nop");
}
static void bench_high_task(void *arg)
{
    (void)arg;
    for (;;) {
        ulTaskNotifyTake(pdTRUE,portMAX_DELAY);
        uint32_t t=HAL_GetTick(); uint16_t us=micros();
        if (STAGE_DIAG==6 || STAGE_DIAG==7) {
            bench_wait[bench_round]=(uint16_t)(us-(STAGE_DIAG==7?irq_at:(uint16_t)bench_start));
        } else {
            xSemaphoreTake(bench_gate,portMAX_DELAY);
            bench_wait[bench_round]=HAL_GetTick()-t;
            xSemaphoreGive(bench_gate);
        }
        xTaskNotifyGive(bench_report);
    }
}
static void bench_mid_task(void *arg)
{
    (void)arg;
    for (;;) {
        ulTaskNotifyTake(pdTRUE,portMAX_DELAY);
        ++bench_mid_runs; bench_busy(120);
    }
}
static void bench_low_task(void *arg)
{
    (void)arg;
    for (;;) {
        ulTaskNotifyTake(pdTRUE,portMAX_DELAY);
        ++bench_low_runs;
        if (STAGE_DIAG==6) {
            GPIOA->BSRR=GPIO_PIN_6;
            bench_start=micros(); xTaskNotifyGive(bench_high);
            GPIOA->BSRR=GPIO_PIN_6<<16;
        } else {
            xSemaphoreTake(bench_gate,portMAX_DELAY);
            /* Scheduler lock makes both competitors ready while low still owns. */
            vTaskSuspendAll(); xTaskNotifyGive(bench_high); xTaskNotifyGive(bench_mid); xTaskResumeAll();
            bench_busy(80); xSemaphoreGive(bench_gate);
        }
    }
}
static void bench_stack_use(unsigned depth)
{
    volatile uint32_t pad[32];
    for (unsigned i=0;i<32;++i) pad[i]=i+depth;
    if (depth) bench_stack_use(depth-1);
    if (pad[depth&31U]==UINT32_MAX) fatal("FATAL pad\r\n");
}
static void bench_stack_task(void *arg)
{
    (void)arg; stage_scheduler_running=1;
    printf("BENCH stack words=%u check=%u\r\n",(unsigned)STAGE_STACK_WORDS,(unsigned)configCHECK_FOR_STACK_OVERFLOW);
    bench_stack_use(2);
    printf("BENCH stack continued hwm=%u\r\n",(unsigned)uxTaskGetStackHighWaterMark(NULL));
    vTaskDelay(1); fatal("BENCH stack done\r\n");
}
static uint32_t bench_runtime_for(TaskStatus_t *states,unsigned n,TaskHandle_t handle)
{
    for (unsigned i=0;i<n;++i) if (states[i].xHandle==handle) return states[i].ulRunTimeCounter;
    return 0;
}
static void bench_report_task(void *arg)
{
    (void)arg; stage_scheduler_running=1;
    printf("BENCH start mode=%u tick=%u\r\n",(unsigned)STAGE_DIAG,(unsigned)configTICK_RATE_HZ);
    if (STAGE_DIAG==1 || STAGE_DIAG==2 || STAGE_DIAG==6 || STAGE_DIAG==7) {
        for (bench_round=0;bench_round<30;++bench_round) {
            if (STAGE_DIAG!=7) xTaskNotifyGive(bench_low);
            else printf("BENCH ready trial=%lu\r\n",(unsigned long)bench_round);
            ulTaskNotifyTake(pdTRUE,portMAX_DELAY);
            printf("BENCH trial=%lu latency=%lu unit=%s\r\n",(unsigned long)bench_round,
                (unsigned long)bench_wait[bench_round],STAGE_DIAG>=6?"us":"ms");
            vTaskDelay(pdMS_TO_TICKS(150));
        }
    } else if (STAGE_DIAG==3) {
        for (unsigned n=0;n<30;++n) {
            TaskStatus_t before[6],after[6]; uint32_t total;
            unsigned nb=uxTaskGetSystemState(before,6,&total);
            bench_start=HAL_GetTick(); bench_mode=1;
            xTaskNotifyGive(bench_high);
            /* High preempts this call, then blocks after its busy interval. */
            unsigned na=uxTaskGetSystemState(after,6,&total);
            printf("BENCH starvation=%u elapsed_ms=%lu low_delta=%lu idle_delta=%lu\r\n",n,
                (unsigned long)bench_elapsed,
                (unsigned long)(bench_runtime_for(after,na,bench_low)-bench_runtime_for(before,nb,bench_low)),
                (unsigned long)(bench_runtime_for(after,na,xTaskGetIdleTaskHandle())-bench_runtime_for(before,nb,xTaskGetIdleTaskHandle())));
            vTaskDelay(pdMS_TO_TICKS(100));
        }
    } else if (STAGE_DIAG==4) {
        QueueHandle_t q=xQueueCreate(4,sizeof(uint32_t)); configASSERT(q);
        uint32_t dropped=0,item=1,kept=0;
        for (unsigned n=0;n<100;++n) if (xQueueSend(q,&item,0)!=pdPASS) ++dropped;
        uint32_t t=HAL_GetTick(); BaseType_t ok=xQueueSend(q,&item,pdMS_TO_TICKS(20));
        uint32_t elapsed=HAL_GetTick()-t;
        while (xQueueReceive(q,&item,0)==pdPASS) ++kept;
        printf("BENCH queue sent=100 kept=%lu dropped=%lu timeout=%u wait_ms=%lu\r\n",
            (unsigned long)kept,(unsigned long)dropped,ok!=pdPASS,(unsigned long)elapsed);
    }
    puts("BENCH done\r"); vTaskSuspend(NULL); for (;;) {}
}
static void bench_starver(void *arg)
{
    (void)arg;
    for (;;) {
        ulTaskNotifyTake(pdTRUE,portMAX_DELAY); bench_busy(200);
        bench_elapsed=HAL_GetTick()-bench_start;
    }
}
static void bench_idle_low(void *arg)
{ (void)arg; for (;;) { ++bench_low_runs; vTaskDelay(1); } }
static void stage_osbench_start(UART_HandleTypeDef *uart)
{
    (void)uart;
#if STAGE_DIAG == 5
    configASSERT(xTaskCreate(bench_stack_task,"stacktest",STAGE_STACK_WORDS,0,3,&tasks[0])==pdPASS);
#else
    bench_gate=STAGE_DIAG==2?xSemaphoreCreateBinary():xSemaphoreCreateMutex(); configASSERT(bench_gate);
    if (STAGE_DIAG==2) xSemaphoreGive(bench_gate);
    configASSERT(xTaskCreate(bench_report_task,"report",512,0,2,&bench_report)==pdPASS); tasks[3]=bench_report;
    if (STAGE_DIAG==3) {
        configASSERT(xTaskCreate(bench_starver,"highbusy",192,0,5,&bench_high)==pdPASS);
        configASSERT(xTaskCreate(bench_idle_low,"low",128,0,1,&bench_low)==pdPASS);
    } else {
        configASSERT(xTaskCreate(bench_high_task,"high",192,0,5,&bench_high)==pdPASS);
        configASSERT(xTaskCreate(bench_mid_task,"middle",192,0,3,&bench_mid)==pdPASS);
        configASSERT(xTaskCreate(bench_low_task,"low",192,0,1,&bench_low)==pdPASS);
    }
    tasks[0]=bench_high; tasks[2]=bench_mid; tasks[4]=bench_low;
#endif
    if (STAGE_DIAG==7) {
        HAL_NVIC_SetPriority(USART2_IRQn,2U,0U); HAL_NVIC_EnableIRQ(USART2_IRQn);
        __HAL_UART_ENABLE_IT(uart,UART_IT_RXNE);
    }
    vTaskStartScheduler(); fatal("FATAL diagnostic scheduler\r\n");
}
