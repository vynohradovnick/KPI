#ifndef FREERTOS_CONFIG_H
#define FREERTOS_CONFIG_H
#include <stdint.h>
extern uint32_t SystemCoreClock;
#ifndef STAGE_TICK_HZ
#define STAGE_TICK_HZ 1000
#endif
#ifndef STAGE_HEAP_SIZE
#define STAGE_HEAP_SIZE 8192
#endif
#ifndef STAGE_STACK_CHECK
#define STAGE_STACK_CHECK 2
#endif
#define configUSE_PREEMPTION 1
#define configENABLE_MPU 0
#define configUSE_TIME_SLICING 1
#define configCPU_CLOCK_HZ SystemCoreClock
#define configTICK_RATE_HZ STAGE_TICK_HZ
#define configMAX_PRIORITIES 6
#define configMINIMAL_STACK_SIZE 96
#define configMAX_TASK_NAME_LEN 12
#define configUSE_16_BIT_TICKS 0
#define configIDLE_SHOULD_YIELD 1
#define configUSE_MUTEXES 1
#define configUSE_COUNTING_SEMAPHORES 0
#define configUSE_RECURSIVE_MUTEXES 0
#define configQUEUE_REGISTRY_SIZE 0
#define configUSE_TIMERS 0
#define configSUPPORT_DYNAMIC_ALLOCATION 0
#define configSUPPORT_STATIC_ALLOCATION 1
#define configTOTAL_HEAP_SIZE STAGE_HEAP_SIZE
#define configCHECK_FOR_STACK_OVERFLOW STAGE_STACK_CHECK
#define configUSE_MALLOC_FAILED_HOOK 1
#define configUSE_IDLE_HOOK 1
#define configUSE_TICK_HOOK 1
#define configUSE_TRACE_FACILITY 1
#define configGENERATE_RUN_TIME_STATS 1
#define configUSE_STATS_FORMATTING_FUNCTIONS 0
#define configUSE_NEWLIB_REENTRANT 0
#define configUSE_TASK_NOTIFICATIONS 1
#define INCLUDE_vTaskDelay 1
#define INCLUDE_xTaskDelayUntil 1
#define INCLUDE_vTaskSuspend 1
#define INCLUDE_vTaskDelete 0
#define INCLUDE_uxTaskPriorityGet 1
#define INCLUDE_vTaskPrioritySet 1
#define INCLUDE_uxTaskGetStackHighWaterMark 1
#define INCLUDE_xTaskGetCurrentTaskHandle 1
#define INCLUDE_xTaskGetIdleTaskHandle 1
#define INCLUDE_xTaskGetSchedulerState 1
void stage_assert(const char *file, int line);
void stage_trace(void *task);
uint32_t stage_runtime(void);
#define configASSERT(x) do { if (!(x)) stage_assert(__FILE_NAME__,__LINE__); } while (0)
#define portCONFIGURE_TIMER_FOR_RUN_TIME_STATS() ((void)0)
#define portGET_RUN_TIME_COUNTER_VALUE() stage_runtime()
#define traceTASK_SWITCHED_IN() stage_trace((void *)pxCurrentTCB)
#ifdef STAGE_QP_PRODUCT
void stage_queue_trace(void *queue,unsigned action);
#define traceQUEUE_SEND(q) stage_queue_trace((void *)(q),1U)
#define traceQUEUE_SEND_FROM_ISR(q) stage_queue_trace((void *)(q),1U)
#define traceQUEUE_RECEIVE(q) stage_queue_trace((void *)(q),2U)
#define traceBLOCKING_ON_QUEUE_RECEIVE(q) stage_queue_trace((void *)(q),3U)
#endif
#define vPortSVCHandler SVC_Handler
#define xPortPendSVHandler PendSV_Handler
#endif
