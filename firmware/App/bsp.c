#include "app.h"
#include "main.h"
#include <stdio.h>
#include <string.h>
#ifdef STAGE_QP_PRODUCT
#include "product.h"
#endif
#ifdef STAGE_QP_IMU
#include "bus_irq.h"
#endif
Q_DEFINE_THIS_MODULE("stage_bsp")

static ADC_HandleTypeDef adc;
#ifdef STAGE_QP_PRODUCT
static StackType_t cue_stack[128], light_stack[128], console_stack[512],journal_stack[128];
static QEvtPtr journal_queue[6];
#else
static StackType_t cue_stack[192], light_stack[160], console_stack[512];
#endif
static QEvtPtr cue_queue[12], light_queue[4], console_queue[12];
#ifdef STAGE_QP_IMU
#ifdef STAGE_QP_PRODUCT
static StackType_t imu_stack[128];
#else
static StackType_t imu_stack[192];
#endif
static QEvtPtr imu_queue[6];
#endif
#ifdef STAGE_QP_PRODUCT
static QF_MPOOL_EL(SampleEvt) samples[8];
static QF_MPOOL_EL(ImuEvt) payloads[8];
static QF_MPOOL_EL(LineEvt) lines[4];
_Static_assert(sizeof(ImuEvt)<=sizeof(LineEvt),"IMU pool");
_Static_assert(sizeof(JournalResultEvt)<=sizeof(LineEvt),"Journal pool");
_Static_assert(sizeof(StatusEvt)<=sizeof(LineEvt),"Status pool");
#else
static QF_MPOOL_EL(SampleEvt) samples[16];
static QF_MPOOL_EL(LineEvt) lines[4];
#endif
static StaticTask_t idle_tcb;
static StackType_t idle_stack[configMINIMAL_STACK_SIZE];
static volatile uint32_t irq_losses, rx_drops, adc_interrupts, pir_interrupts;
typedef struct {uint32_t time_ms;uint16_t value;} Capture;
static Capture pir_capture[4],adc_capture;
static volatile uint8_t pir_write,pir_read,adc_pending;
static uint8_t rx_bytes[256];
static volatile uint8_t rx_write,rx_read,rx_gap;
static uint32_t rx_frame_drops;
#ifdef STAGE_QP_IMU
static BusEvt bus_capture;
static volatile uint8_t bus_pending;
#endif
static QEvt const boot = QEVT_INITIALIZER(CONSOLE_BOOT_SIG);
#ifdef STAGE_QP_PRODUCT
/* Console produces bytes and USART2 consumes them. The slot before the
 * read index stays empty so equality always means an empty ring. */
static uint8_t tx_bytes[256];
static volatile uint8_t tx_read, tx_write;
static volatile bool tx_requested;
static QEvt const tx_ready = QEVT_INITIALIZER(CONSOLE_TX_SIG);
void BSP_tx_request(void) { tx_requested = true; }
#endif

bool BSP_pir(void) { return (GPIOA->IDR & GPIO_PIN_8) != 0U; }
void BSP_led(bool on) { GPIOA->BSRR = on ? GPIO_PIN_5 : GPIO_PIN_5 << 16; }
uint32_t BSP_now(void) { return HAL_GetTick(); }
#ifdef STAGE_QP_PRODUCT
void BSP_mount(bool on) {GPIOA->BSRR=on?GPIO_PIN_12:GPIO_PIN_12<<16;}
void BSP_journal_mark(bool on) {GPIOA->BSRR=on?GPIO_PIN_6:GPIO_PIN_6<<16;}
void BSP_log_mark(bool on) {GPIOB->BSRR=on?GPIO_PIN_3:GPIO_PIN_3<<16;}
void BSP_reset(void) {NVIC_SystemReset();}
uint32_t BSP_rx_drops(void) {return rx_drops;}
uint16_t BSP_us(void) {return (uint16_t)TIM3->CNT;}
#endif
uint32_t stage_runtime(void) { return HAL_GetTick(); }
void BSP_work(unsigned code) {
#ifdef STAGE_QP_PRODUCT
    GPIOA->BSRR=code?GPIO_PIN_7:GPIO_PIN_7<<16;
#else
    if (code == 1U) {
        GPIOA->BSRR = GPIO_PIN_7;
        GPIOA->BSRR = GPIO_PIN_7 << 16;
    }
#endif
}
void BSP_confirm(void) {
#ifndef STAGE_QP_PRODUCT
    GPIOA->BSRR = GPIO_PIN_6;
    GPIOA->BSRR = GPIO_PIN_6 << 16;
#endif
}
void stage_trace(void *task) {
    unsigned id = task == AO_Cue->thread ? 1U :
                  task == AO_Light->thread ? 2U :
                  task == AO_Console->thread ? 4U : 0U;
#ifdef STAGE_QP_IMU
    if(task==AO_Imu->thread) id=3U;
#endif
#ifdef STAGE_QP_PRODUCT
    if(task==AO_Journal->thread)id=5U;
#endif
    uint32_t const mask = GPIO_PIN_4 | GPIO_PIN_9 | GPIO_PIN_10;
    uint32_t const bits = ((id & 1U) ? GPIO_PIN_4 : 0U) |
        ((id & 2U) ? GPIO_PIN_9 : 0U) | ((id & 4U) ? GPIO_PIN_10 : 0U);
    GPIOA->BSRR = ((mask & ~bits) << 16) | bits;
}
void vApplicationIdleHook(void) { }
void vApplicationGetIdleTaskMemory(StaticTask_t **tcb, StackType_t **stack, uint32_t *words) {
    *tcb = &idle_tcb; *stack = idle_stack; *words = configMINIMAL_STACK_SIZE;
}
/* Peripheral ISRs capture driver-private data. Only this kernel ISR delivers it. */
static void deliver_captures(BaseType_t *woken) {
    for(unsigned budget=0;budget<3U && pir_read!=pir_write;++budget) {
        Capture const input=pir_capture[pir_read];
        pir_read=(uint8_t)((pir_read+1U)%4U);
        PirEvt *event;
        Q_NEW_X_FROM_ISR(event,PirEvt,0U,PIR_EDGE_SIG);
        if(event) {
            event->time_ms=input.time_ms;event->high=(uint8_t)input.value;
            if(!QACTIVE_POST_X_FROM_ISR(AO_Cue,&event->super,1U,woken,NULL))++irq_losses;
        } else ++irq_losses;
    }
    if(adc_pending) {
        Capture const input=adc_capture;adc_pending=0;
        SampleEvt *event;
        Q_NEW_X_FROM_ISR(event,SampleEvt,0U,ADC_DONE_SIG);
        if(event) {
            event->raw=input.value;event->time_ms=input.time_ms;
            if(!QACTIVE_POST_X_FROM_ISR(AO_Light,&event->super,1U,woken,NULL))++irq_losses;
        } else ++irq_losses;
    }
#ifdef STAGE_QP_IMU
    if(bus_pending) {
        BusEvt *event;
        Q_NEW_X_FROM_ISR(event,BusEvt,0U,BUS_DONE_SIG);
        if(event) {
            event->generation=bus_capture.generation;event->error=bus_capture.error;
            event->length=bus_capture.length;memcpy(event->bytes,bus_capture.bytes,event->length);
            if(!QACTIVE_POST_X_FROM_ISR(AO_Imu,&event->super,1U,woken,NULL))++irq_losses;
        } else ++irq_losses;
        bus_pending=0;
    }
#endif
#ifdef STAGE_QP_PRODUCT
    if(tx_requested && (uint8_t)(tx_write + 1U) != tx_read &&
        QACTIVE_POST_X_FROM_ISR(AO_Console,&tx_ready,1U,woken,NULL))tx_requested=false;
#endif
    static char line[64];static unsigned length;static bool discard;
    if(rx_gap) {rx_gap=0;rx_read=rx_write;length=0;discard=true;++rx_frame_drops;}
    unsigned frames=0U;
    for(unsigned budget=0;budget<32U && frames<2U && rx_read!=rx_write;++budget) {
        uint8_t const byte=rx_bytes[rx_read];
        if(byte=='\r' || byte=='\n') {
            if(length || discard) {
                /* Keep the delimiter and assembled frame until Console can accept it. */
                LineEvt *event;
                Q_NEW_X_FROM_ISR(event,LineEvt,1U,CONSOLE_LINE_SIG);
                if(!event)break;
                if(discard)memcpy(event->text,"__overlong__",13);
                else {memcpy(event->text,line,length);event->text[length]='\0';}
                if(!QACTIVE_POST_X_FROM_ISR(AO_Console,&event->super,2U,woken,NULL))break;
                ++frames;
            }
            length=0;discard=false;
        } else if(!discard) {
            if(length+1U<sizeof(line))line[length++]=(char)byte;
            else {length=0;discard=true;}
        }
        ++rx_read;
    }
}
void SysTick_Handler(void) {
    GPIOB->BSRR = GPIO_PIN_0;
    if (xTaskGetSchedulerState() != taskSCHEDULER_NOT_STARTED) {
        extern void xPortSysTickHandler(void);
        uwTick += 1000U / STAGE_TICK_HZ;
        xPortSysTickHandler();
    } else { HAL_IncTick(); }
    GPIOB->BSRR = GPIO_PIN_0 << 16;
}
void vApplicationTickHook(void) {
    BaseType_t woken = pdFALSE;
    deliver_captures(&woken);
    QTIMEEVT_TICK_FROM_ISR(0U, &woken, NULL);
    portYIELD_FROM_ISR(woken);
}
void EXTI4_15_IRQHandler(void) {
    HAL_GPIO_EXTI_IRQHandler(GPIO_PIN_8);
    HAL_GPIO_EXTI_IRQHandler(User_Button_Pin);
}
static void pir_edge(uint16_t pin) {
    if (pin == GPIO_PIN_8) {
        ++pir_interrupts;
        uint8_t const next=(uint8_t)((pir_write+1U)%4U);
        if(next==pir_read)++irq_losses;
        else {pir_capture[pir_write]=(Capture){HAL_GetTick(),BSP_pir()};__DMB();pir_write=next;}
    }
}
void HAL_GPIO_EXTI_Rising_Callback(uint16_t pin) { pir_edge(pin); }
void HAL_GPIO_EXTI_Falling_Callback(uint16_t pin) { pir_edge(pin); }
bool BSP_adc_start(void) {
    if ((ADC1->CR & ADC_CR_ADSTART) != 0U) { return false; }
    GPIOA->BSRR = GPIO_PIN_1;
    ADC1->ISR = ADC_ISR_EOC | ADC_ISR_EOS | ADC_ISR_OVR;
    ADC1->IER = ADC_IER_EOCIE;
    ADC1->CR |= ADC_CR_ADSTART;
    return true;
}
void BSP_adc_abort(void) {
    ADC1->IER = 0U;
    if ((ADC1->CR & ADC_CR_ADSTART) != 0U) { ADC1->CR |= ADC_CR_ADSTP; }
    GPIOA->BSRR = GPIO_PIN_1 << 16;
}
void ADC1_IRQHandler(void) {
    if ((ADC1->ISR & ADC_ISR_EOC) != 0U) {
        uint16_t const raw = (uint16_t)ADC1->DR;
        ADC1->IER = 0U;
        ADC1->ISR = ADC_ISR_EOC | ADC_ISR_EOS;
        GPIOA->BSRR = GPIO_PIN_1 << 16;
        ++adc_interrupts;
        if(adc_pending)++irq_losses;
        else {adc_capture=(Capture){HAL_GetTick(),raw};__DMB();adc_pending=1;}
    }
}
#ifdef STAGE_QP_IMU
void BSP_bus_done_from_isr(uint32_t generation,uint32_t error,uint8_t const *bytes,uint8_t length) {
    if(bus_pending)++irq_losses;
    else {
        bus_capture.generation=generation;bus_capture.error=error;bus_capture.length=length;
        memcpy(bus_capture.bytes,bytes,length);__DMB();bus_pending=1;
    }
}
#endif
void USART2_IRQHandler(void) {
    GPIOA->BSRR = GPIO_PIN_11;
    if (USART2->ISR & USART_ISR_ORE) { USART2->ICR = USART_ICR_ORECF; ++rx_drops;rx_gap=1; }
    if (USART2->ISR & USART_ISR_RXNE_RXFNE) {
        uint8_t const byte = (uint8_t)USART2->RDR;
        uint8_t const next=(uint8_t)(rx_write+1U);
        if(next==rx_read) {++rx_drops;rx_gap=1;}
        else {rx_bytes[rx_write]=byte;__DMB();rx_write=next;}
    }
#ifdef STAGE_QP_PRODUCT
    if ((USART2->CR1 & USART_CR1_TXEIE_TXFNFIE) &&
        (USART2->ISR & USART_ISR_TXE_TXFNF)) {
        if (tx_read != tx_write) {
            USART2->TDR = tx_bytes[tx_read++];
        } else {
            USART2->CR1 &= ~USART_CR1_TXEIE_TXFNFIE;
        }
    }
#endif
    GPIOA->BSRR = GPIO_PIN_11 << 16;
}
bool BSP_tx_byte(uint8_t byte) {
#ifdef STAGE_QP_PRODUCT
    uint8_t const next = (uint8_t)(tx_write + 1U);
    if (next == tx_read) return false;
    tx_bytes[tx_write] = byte;
    __DMB();
    tx_write = next;
    USART2->CR1 |= USART_CR1_TXEIE_TXFNFIE;
#else
    if (!(USART2->ISR & USART_ISR_TXE_TXFNF)) { return false; }
    USART2->TDR = byte;
#endif
    return true;
}
size_t BSP_tasks(char *dst, size_t capacity) {
    TaskStatus_t tasks[6];
    uint32_t total = 0U;
    UBaseType_t const n = uxTaskGetSystemState(tasks, 6U, &total);
    size_t used = 0;
    for (UBaseType_t i = 0; i < n && used < capacity; ++i) {
        int count = snprintf(dst + used, capacity - used,
#ifdef STAGE_QP_PRODUCT
            "OS task=%s runtime_ms=%lu total_ms=%lu free_min_words=%u prio=%u\r\n",
#else
            "OS name=%s runtime_ms=%lu total_ms=%lu free_min_words=%u prio=%u\r\n",
#endif
            tasks[i].pcTaskName, (unsigned long)tasks[i].ulRunTimeCounter,
            (unsigned long)total, (unsigned)tasks[i].usStackHighWaterMark,
            (unsigned)tasks[i].uxCurrentPriority);
        if (count < 0 || (size_t)count >= capacity - used) { break; }
        used += (size_t)count;
    }
    (void)snprintf(dst + used, capacity - used, "IRQ pir=%lu adc=%lu lost=%lu rx_drop=%lu frame_drop=%lu\r\n",
        (unsigned long)pir_interrupts, (unsigned long)adc_interrupts,
        (unsigned long)irq_losses, (unsigned long)rx_drops,(unsigned long)rx_frame_drops);
#ifdef STAGE_QP_IMU
    used=strlen(dst);
    StageBusInfo const bus=BSP_bus_info();
    (void)snprintf(dst+used,capacity-used,"BUS irq=%lu flags=%lu abort=%lu phase=%lu\r\n",
        (unsigned long)bus.irq_count,(unsigned long)bus.last_irq,
        (unsigned long)bus.abort_status,(unsigned long)bus.phase);
#endif
    return strlen(dst);
}
void BSP_init(void) {
    GPIO_InitTypeDef gpio = {.Pin = GPIO_PIN_8, .Mode = GPIO_MODE_IT_RISING_FALLING, .Pull = GPIO_PULLDOWN};
    HAL_GPIO_Init(GPIOA, &gpio);
    gpio.Pin = GPIO_PIN_1 | GPIO_PIN_4 | GPIO_PIN_5 | GPIO_PIN_6 | GPIO_PIN_7 |
        GPIO_PIN_9 | GPIO_PIN_10 | GPIO_PIN_11 | GPIO_PIN_12;
    gpio.Mode = GPIO_MODE_OUTPUT_PP; gpio.Pull = GPIO_NOPULL;
    HAL_GPIO_Init(GPIOA, &gpio);
    gpio.Pin = GPIO_PIN_0 | GPIO_PIN_3; HAL_GPIO_Init(GPIOB, &gpio);
    __HAL_RCC_TIM3_CLK_ENABLE(); TIM3->PSC = SystemCoreClock / 1000000U - 1U;
    TIM3->ARR = 0xffffU; TIM3->EGR = TIM_EGR_UG; TIM3->CR1 = TIM_CR1_CEN;
    __HAL_RCC_ADC_CLK_ENABLE();
    gpio.Pin = GPIO_PIN_0; gpio.Mode = GPIO_MODE_ANALOG; HAL_GPIO_Init(GPIOA, &gpio);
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
    ADC_ChannelConfTypeDef channel = {.Channel = ADC_CHANNEL_0, .Rank = ADC_REGULAR_RANK_1,
        .SamplingTime = ADC_SAMPLINGTIME_COMMON_1};
    configASSERT(HAL_ADC_Init(&adc) == HAL_OK);
    configASSERT(HAL_ADCEx_Calibration_Start(&adc) == HAL_OK);
    configASSERT(HAL_ADC_ConfigChannel(&adc, &channel) == HAL_OK);
    /* Calibration/first enable occurs before any AO task or RTC step. */
    configASSERT(HAL_ADC_Start(&adc) == HAL_OK);
    configASSERT(HAL_ADC_PollForConversion(&adc, 2U) == HAL_OK);
    (void)HAL_ADC_GetValue(&adc);
    ADC1->ISR = ADC_ISR_EOC | ADC_ISR_EOS;
    QF_init();
    QF_poolInit(samples, sizeof(samples), sizeof(samples[0]));
#ifdef STAGE_QP_PRODUCT
    QF_poolInit(payloads,sizeof(payloads),sizeof(payloads[0]));
#endif
    QF_poolInit(lines, sizeof(lines), sizeof(lines[0]));
}
void BSP_start(void) {
    QActive_setAttr(AO_Cue, TASK_NAME_ATTR, "cue");
    QActive_setAttr(AO_Light, TASK_NAME_ATTR, "light");
    QActive_setAttr(AO_Console, TASK_NAME_ATTR, "console");
#ifdef STAGE_QP_PRODUCT
    QActive_setAttr(AO_Journal,TASK_NAME_ATTR,"journal");
    QActive_start(AO_Journal,1U,journal_queue,Q_DIM(journal_queue),journal_stack,sizeof(journal_stack),NULL);
    QActive_start(AO_Console,2U,console_queue,Q_DIM(console_queue),console_stack,sizeof(console_stack),NULL);
    QActive_start(AO_Light,4U,light_queue,Q_DIM(light_queue),light_stack,sizeof(light_stack),NULL);
    QActive_start(AO_Cue,5U,cue_queue,Q_DIM(cue_queue),cue_stack,sizeof(cue_stack),NULL);
#else
    QActive_start(AO_Console, 1U, console_queue, Q_DIM(console_queue), console_stack, sizeof(console_stack), NULL);
    QActive_start(AO_Light, 3U, light_queue, Q_DIM(light_queue), light_stack, sizeof(light_stack), NULL);
    QActive_start(AO_Cue, 4U, cue_queue, Q_DIM(cue_queue), cue_stack, sizeof(cue_stack), NULL);
#endif
#ifdef STAGE_QP_IMU
    QActive_setAttr(AO_Imu,TASK_NAME_ATTR,"imu");
    QActive_start(AO_Imu,
#ifdef STAGE_QP_PRODUCT
        3U,
#else
        2U,
#endif
        imu_queue,Q_DIM(imu_queue),imu_stack,sizeof(imu_stack),NULL);
#endif
    QACTIVE_POST(AO_Console, &boot, NULL);
}
void QF_onStartup(void) {
#ifdef STAGE_QP_IMU
    HAL_NVIC_SetPriority(I2C1_IRQn,2U,0U);HAL_NVIC_EnableIRQ(I2C1_IRQn);
#endif
    HAL_NVIC_SetPriority(EXTI4_15_IRQn, 2U, 0U); HAL_NVIC_EnableIRQ(EXTI4_15_IRQn);
    HAL_NVIC_SetPriority(ADC1_IRQn, 2U, 0U); HAL_NVIC_EnableIRQ(ADC1_IRQn);
    HAL_NVIC_SetPriority(USART2_IRQn, 2U, 0U); HAL_NVIC_EnableIRQ(USART2_IRQn);
    USART2->CR1 |= USART_CR1_RXNEIE_RXFNEIE;
}
void QF_onCleanup(void) { }
static void fatal_text(char const *text) {
    for(char const *p=text;*p;++p) {
        for(volatile unsigned n=0;n<6000U;++n) {__NOP();}
        if(USART2->ISR&USART_ISR_TXE_TXFNF)USART2->TDR=(uint8_t)*p;
    }
}
Q_NORETURN Q_onError(char const *module, int_t id) {
    __disable_irq();
    char line[96];
    (void)snprintf(line, sizeof(line), "FATAL QP module=%s id=%ld\r\n", module, (long)id);
    fatal_text(line);
    if(id==630) {
        unsigned imu_queued=0;
#ifdef STAGE_QP_IMU
        if(AO_Imu->eQueue)imu_queued=(unsigned)uxQueueMessagesWaitingFromISR(AO_Imu->eQueue);
#endif
        (void)snprintf(line,sizeof(line),"QUEUES cue=%u light=%u console=%u imu=%u\r\n",
            AO_Cue->eQueue?(unsigned)uxQueueMessagesWaitingFromISR(AO_Cue->eQueue):0U,
            AO_Light->eQueue?(unsigned)uxQueueMessagesWaitingFromISR(AO_Light->eQueue):0U,
            AO_Console->eQueue?(unsigned)uxQueueMessagesWaitingFromISR(AO_Console->eQueue):0U,imu_queued);
        fatal_text(line);
#ifndef STAGE_QP_PRODUCT
        uint32_t const *words=(uint32_t const *)&AO_Cue->osObject.task;
        (void)snprintf(line,sizeof(line),"CUE_TCB address=%08lx ICSR=%08lx\r\n",
            (unsigned long)(uintptr_t)AO_Cue->thread,(unsigned long)SCB->ICSR);fatal_text(line);
        for(unsigned i=0;i<24U && i<sizeof(StaticTask_t)/sizeof(uint32_t);i+=4) {
            (void)snprintf(line,sizeof(line),"TCB w%u=%08lx %08lx %08lx %08lx\r\n",i,
                (unsigned long)words[i],(unsigned long)words[i+1],
                (unsigned long)words[i+2],(unsigned long)words[i+3]);fatal_text(line);
        }
#endif
    }
    for (;;) { __NOP(); }
}
void stage_assert(char const *file, int line) { Q_onError(file, line); }
void vApplicationStackOverflowHook(TaskHandle_t task, char *name) {
    (void)task; Q_onError(name, 3001);
}
void vApplicationMallocFailedHook(void) { Q_onError("malloc", 3002); }
void HardFault_Handler(void) { Q_onError("HardFault", 3003); }
void NMI_Handler(void) { Q_onError("NMI", 3004); }
