/*============================================================================
 * 文件   ：FreeRTOSConfig.h
 * 功能   ：FreeRTOS V11.3.1 配置文件（STM32F103VET6 / Keil ARMCC / RVDS ARM_CM3 移植）
 *
 * 说明：
 *   · 内核源码在 Demo_Code\FreeRTOS\ 目录（从 D:\FreeRTOS-LTS 拷贝的 V11.3.1 子集）
 *   · 时基：SysTick 1ms 中断（configTICK_RATE_HZ = 1000），由 FreeRTOS 接管；
 *           控制节拍 500ms 在 LedTask 里用 2 次 500ms 超时实现（每色 1 秒）
 *   · 中断优先级分组用 NVIC_PriorityGroup_4（4 位全是抢占优先级），
 *           凡是调用 xxxFromISR 的中断（EXTI0 / EXTI15_10 / USART1）
 *           抢占优先级必须 >= configLIBRARY_MAX_SYSCALL_INTERRUPT_PRIORITY（这里取 6）
 *===========================================================================*/

#ifndef FREERTOS_CONFIG_H
#define FREERTOS_CONFIG_H

/*--------------------------- 调度器 / 时钟 ---------------------------*/
#define configUSE_PREEMPTION                       1
#define configUSE_PORT_OPTIMISED_TASK_SELECTION    1
#define configUSE_TICKLESS_IDLE                    0
#define configCPU_CLOCK_HZ                         ( 72000000UL )
#define configTICK_RATE_HZ                         ( ( TickType_t ) 1000 )   /* 1ms 一个 tick */
#define configMAX_PRIORITIES                       ( 7 )
#define configMINIMAL_STACK_SIZE                   ( ( unsigned short ) 128 ) /* 单位：字（4 字节） */
#define configMAX_TASK_NAME_LEN                    ( 16 )
#define configUSE_16_BIT_TICKS                     0
#define configIDLE_SHOULD_YIELD                    1
#define configUSE_TIME_SLICING                     1
#define configUSE_TICK_HOOK                        0
#define configUSE_IDLE_HOOK                        0

/*--------------------------- 内存 / 堆 ---------------------------*/
#define configSUPPORT_STATIC_ALLOCATION            0
#define configSUPPORT_DYNAMIC_ALLOCATION           1
#define configTOTAL_HEAP_SIZE                      ( ( size_t ) ( 10 * 1024 ) )   /* heap_4，10KB */
#define configAPPLICATION_ALLOCATED_HEAP           0
#define configUSE_MALLOC_FAILED_HOOK               1
#define configCHECK_FOR_STACK_OVERFLOW             2

/*--------------------------- 任务间通信 ---------------------------*/
#define configUSE_TASK_NOTIFICATIONS               1
#define configTASK_NOTIFICATION_ARRAY_ENTRIES      1
#define configUSE_MUTEXES                          1
#define configUSE_RECURSIVE_MUTEXES                0
#define configUSE_COUNTING_SEMAPHORES              0
#define configQUEUE_REGISTRY_SIZE                  0
#define configUSE_QUEUE_SETS                       0

/*--------------------------- 软件定时器（本例不用） ---------------------------*/
#define configUSE_TIMERS                           0
#define configTIMER_TASK_PRIORITY                  ( 2 )
#define configTIMER_QUEUE_LENGTH                   10
#define configTIMER_TASK_STACK_DEPTH               ( configMINIMAL_STACK_SIZE )

/*--------------------------- 调试 / 统计 ---------------------------*/
#define configUSE_TRACE_FACILITY                   0
#define configUSE_STATS_FORMATTING_FUNCTIONS       0
#define configGENERATE_RUN_TIME_STATS              0

/*--------------------------- Cortex-M3 中断优先级 ---------------------------*/
/* STM32F103 只有 4 位有效优先级位（高 4 位） */
#define configPRIO_BITS                                4
#define configLIBRARY_LOWEST_INTERRUPT_PRIORITY        15
#define configLIBRARY_MAX_SYSCALL_INTERRUPT_PRIORITY   5
#define configKERNEL_INTERRUPT_PRIORITY \
        ( configLIBRARY_LOWEST_INTERRUPT_PRIORITY << ( 8 - configPRIO_BITS ) )
#define configMAX_SYSCALL_INTERRUPT_PRIORITY \
        ( configLIBRARY_MAX_SYSCALL_INTERRUPT_PRIORITY << ( 8 - configPRIO_BITS ) )

/*--------------------------- 三个内核异常处理函数 ---------------*/
/* port.c 里定义的是 vPortSVCHandler / xPortPendSVHandler / xPortSysTickHandler，
 * 用下面三个宏把它们映射到 startup_stm32f10x_hd.s 里的向量名。
 * 注意：stm32f10x_it.c 里不能再定义 SVC_Handler / PendSV_Handler / SysTick_Handler，
 *       否则会和 port.c 重复定义。 */
#define vPortSVCHandler     SVC_Handler
#define xPortPendSVHandler  PendSV_Handler
#define xPortSysTickHandler SysTick_Handler

/*--------------------------- API 裁剪 ---------------------------*/
#define INCLUDE_vTaskPrioritySet               1
#define INCLUDE_uxTaskPriorityGet              1
#define INCLUDE_vTaskDelete                    1
#define INCLUDE_vTaskSuspend                   1
#define INCLUDE_vTaskDelay                     1
#define INCLUDE_xTaskDelayUntil                1
#define INCLUDE_xTaskGetSchedulerState         1
#define INCLUDE_xTaskGetCurrentTaskHandle      1
#define INCLUDE_uxTaskGetStackHighWaterMark    1

/*--------------------------- 断言 ---------------------------*/
#define configASSERT( x ) \
    if( ( x ) == 0 ) { taskDISABLE_INTERRUPTS(); for( ;; ); }

#endif /* FREERTOS_CONFIG_H */
