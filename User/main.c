/*============================================================================
 * 工程   ：iSO-STM32（野火「指南者」STM32F103VET6 开发板）
 * 文件   ：main.c
 * 功能   ：FreeRTOS V11.3.1 五任务综合实验
 *
 *   Task1  Led_Task   （优先级 2）：七色灯循环
 *                 红→橙→黄→绿→青→蓝→紫，每色 1 秒（2 个 500ms 控制节拍），
 *                 硬切换无渐变，循环往复；收到开/关/切换命令立即响应。
 *   Task2  Beep_Task  （优先级 3）：蜂鸣器响应
 *                 收到 SOS 命令后按莫尔斯节拍（150ms 单位）播一遍
 *                 S = ···   O = ———   S = ···，整段约 4.6 秒，播完自动停；
 *                 播放中再来 SOS 命令从头重播，来 STOP 命令立即静音。
 *   Task3  Key_Task   （优先级 4）：按键控制（EXTI 外部中断）
 *                 K1（PA0  → EXTI0）    ：蜂鸣器播一遍 SOS
 *                 K2（PC13 → EXTI13）   ：七色灯开/关切换
 *   Task4  Uart_Task  （优先级 4）：串口控制（USART1 RXNE 中断）
 *                 '1' → 灯亮（七色循环，从红色重新开始）
 *                 '2' → 灯灭
 *                 '3' → 蜂鸣器播一遍 SOS
 *                 '4' → 蜂鸣器停
 *                 '0' → 全部关闭（灯灭 + 蜂鸣器停）
 *                 其它字符（回车、换行、空格等）一律忽略
 *   Task5  Dht11_Task （优先级 1）：DHT11 温湿度
 *                 上电 2 秒后开始，之后每 2 秒读一次，串口打印一行：
 *                 DHT11 Temp: 25.0 C  Humi: 45.0 %RH
 *
 * 任务间通信（队列 / 互斥量）：
 *   xLedQueue     (4 项)  ：0=灯灭  1=灯亮  2=开关切换（→ Led_Task）
 *   xBeepQueue    (4 项)  ：0=停    1=SOS           （→ Beep_Task）
 *   xKeyQueue     (4 项)  ：1=K1   2=K2             （EXTI 中断 → Key_Task）
 *   xUartRxQueue  (32 项) ：收到的 '0'~'4' 字符      （USART1 中断 → Uart_Task）
 *   xUartMutex            ：串口打印互斥，防止多个任务同时发字符串互相打乱
 *
 * 时基：
 *   FreeRTOS 接管 SysTick，1ms 一个 tick（见 User\FreeRTOSConfig.h）。
 *   七色灯的 500ms 控制节拍由 Led_Task 的 xQueueReceive 超时 500ms 得到，
 *   2 个节拍换一色 = 1 秒。SOS 每一步的持续毫秒数同样用 xQueueReceive 超时实现。
 *
 * 中断：
 *   USART1_IRQHandler → Usart_Rx_Handler()     （本文件，只做 xQueueSendFromISR）
 *   EXTI0_IRQHandler  → Key_EXTI_Handler(1)    （本文件）
 *   EXTI15_10_IRQHandler → Key_EXTI_Handler(2) （本文件）
 *   SVC_Handler / PendSV_Handler / SysTick_Handler 由 FreeRTOS port.c 提供
 *   （在 FreeRTOSConfig.h 里用宏映射，stm32f10x_it.c 里已删掉这三个）
 *   中断优先级分组：NVIC_PriorityGroup_4（4 位全抢占）；
 *   调 FreeRTOS FromISR API 的中断抢占优先级取 6（>= 5 = configLIBRARY_MAX_SYSCALL_INTERRUPT_PRIORITY）
 *
 * 硬件（对应原理图）：
 *   RGB 共阳 LED：R → PB5(TIM3_CH2)，G → PB0(TIM3_CH3)，B → PB1(TIM3_CH4)
 *                 低电平点亮；TIM3 部分重映射 + 硬件 PWM（8 位，281.25kHz），
 *                 CCR 直接等于亮度 0~255，CCR=0 灭
 *   蜂鸣器     ：PA8 = TIM1_CH1，硬件 PWM 2.7kHz、50% 占空比响，CCR=0 停
 *   按键       ：K1 = PA0 (EXTI0)，K2 = PC13 (EXTI13)
 *   USART1     ：PA9 = TX，PA10 = RX，115200-8-N-1
 *   DHT11      ：DATA → PE6，TIM4 1us 计时（见 User\dht11\bsp_dht11.c）
 *===========================================================================*/

#include "stm32f10x.h"
#include "bsp_dht11.h"

#include "FreeRTOS.h"
#include "task.h"
#include "queue.h"
#include "semphr.h"

/*--------------------------- 一、灯的三根脚（TIM3 三路 PWM） ---------------------------*/
#define RGB_PORT            GPIOB
#define RGB_GPIO_CLK        RCC_APB2Periph_GPIOB
#define RGB_AFIO_CLK        RCC_APB2Periph_AFIO
#define RGB_TIM_CLK         RCC_APB1Periph_TIM3

#define RGB_R_PIN           GPIO_Pin_5      /* 红 → TIM3_CH2 */
#define RGB_G_PIN           GPIO_Pin_0      /* 绿 → TIM3_CH3 */
#define RGB_B_PIN           GPIO_Pin_1      /* 蓝 → TIM3_CH4 */
#define RGB_ALL_PIN         (RGB_R_PIN | RGB_G_PIN | RGB_B_PIN)

/*--------------------------- 二、控制节拍 / 七色循环参数 ---------------------------*/
#define TICK_MS             500     /* 控制节拍：500ms（Led_Task 超时） */
#define HOLD_BEATS          2       /* 每色保持 2 个节拍 = 1000ms */

/*--------------------------- 三、蜂鸣器（TIM1_CH1 → PA8） ---------------------------*/
#define BEEP_PORT           GPIOA
#define BEEP_GPIO_CLK       RCC_APB2Periph_GPIOA
#define BEEP_PIN            GPIO_Pin_8      /* PA8 = TIM1_CH1 默认复用，无需重映射 */

#define BEEP_TIM            TIM1
#define BEEP_TIM_CLK        RCC_APB2Periph_TIM1
#define BEEP_FREQ_HZ        2700u           /* 发声方波频率 2.7kHz */

/*--------------------------- 四、按键（EXTI） ---------------------------*/
#define KEY1_PORT           GPIOA
#define KEY1_PIN            GPIO_Pin_0      /* K1 → PA0  → EXTI0 */
#define KEY2_PORT           GPIOC
#define KEY2_PIN            GPIO_Pin_13     /* K2 → PC13 → EXTI13（EXTI15_10） */

#define KEY_DEBOUNCE_MS     20u             /* 消抖：两次按下事件至少间隔 20ms */

/*--------------------------- 五、SOS 节拍表 ---------------------------*/
#define SOS_UNIT_MS         150                     /* 基本单位 */

typedef struct
{
    uint8_t  on;            /* 1 = 响，0 = 静音 */
    uint16_t ms;            /* 持续毫秒 */
} BuzzerStep;

#define SOS_DOT             (SOS_UNIT_MS)               /* ·  150ms */
#define SOS_DASH            (SOS_UNIT_MS * 3)           /* —  450ms */
#define SOS_GAP             (SOS_UNIT_MS)               /* 符号间隔 150ms */
#define SOS_GAP_LETTER      (SOS_UNIT_MS * 3)           /* 字母间隔 450ms */
#define SOS_GAP_END         (SOS_UNIT_MS * 4)           /* 结束停顿 600ms */

/* … ——— … ：S(3 点) 、O(3 划)、S(3 点) */
static const BuzzerStep SosTable[] =
{
    { 1, SOS_DOT        }, { 0, SOS_GAP },
    { 1, SOS_DOT        }, { 0, SOS_GAP },
    { 1, SOS_DOT        }, { 0, SOS_GAP_LETTER },

    { 1, SOS_DASH       }, { 0, SOS_GAP },
    { 1, SOS_DASH       }, { 0, SOS_GAP },
    { 1, SOS_DASH       }, { 0, SOS_GAP_LETTER },

    { 1, SOS_DOT        }, { 0, SOS_GAP },
    { 1, SOS_DOT        }, { 0, SOS_GAP },
    { 1, SOS_DOT        }, { 0, SOS_GAP_END }
};

#define SOS_STEP_COUNT      (sizeof(SosTable) / sizeof(SosTable[0]))

/*--------------------------- 六、七色表（0~255 亮度） ---------------------------*/
#define COLOR_COUNT         7

static const uint8_t ColorTable[COLOR_COUNT][3] =
{
    /*   R     G     B  */
    {  255,    0,    0 },   /* 0 红 */
    {  255,  127,    0 },   /* 1 橙 */
    {  255,  255,    0 },   /* 2 黄 */
    {    0,  255,    0 },   /* 3 绿 */
    {    0,  255,  255 },   /* 4 青 */
    {    0,    0,  255 },   /* 5 蓝 */
    {  148,    0,  211 }    /* 6 紫 */
};

/*--------------------------- 七、串口 USART1 参数 ---------------------------*/
#define USART_PORT          USART1
#define USART_CLK           RCC_APB2Periph_USART1
#define USART_GPIO_CLK      RCC_APB2Periph_GPIOA
#define USART_TX_PIN        GPIO_Pin_9      /* PA9  → USART1_TX */
#define USART_RX_PIN        GPIO_Pin_10     /* PA10 → USART1_RX */
#define USART_BAUDRATE      115200

/* 调用 FreeRTOS FromISR API 的中断优先级（抢占优先级数值，必须 >= 5） */
#define IRQ_PRIO_UART       6
#define IRQ_PRIO_EXTI       6

/*--------------------------- 八、任务间通信对象 ---------------------------*/
#define LED_CMD_OFF         0u
#define LED_CMD_ON          1u
#define LED_CMD_TOGGLE      2u

#define BEEP_CMD_STOP       0u
#define BEEP_CMD_SOS        1u

#define KEY_EVT_K1          1u
#define KEY_EVT_K2          2u

static QueueHandle_t     xLedQueue     = NULL;  /* → Led_Task   */
static QueueHandle_t     xBeepQueue    = NULL;  /* → Beep_Task  */
static QueueHandle_t     xKeyQueue     = NULL;  /* EXTI 中断 → Key_Task  */
static QueueHandle_t     xUartRxQueue  = NULL;  /* USART1 中断 → Uart_Task */
static SemaphoreHandle_t xUartMutex    = NULL;  /* 串口打印互斥 */

/* 灯当前状态（1 = 七色循环中，0 = 灭）：Led_Task 写，其它任务只读来拼提示语 */
static volatile uint8_t  g_led_on      = 0;

/*--------------------------- 九、蜂鸣器驱动 ---------------------------*/
static uint16_t g_beep_pulse = 0;   /* 响时 CCR1 比较值（50% 占空比） */

static void Beep_Init(void)
{
    GPIO_InitTypeDef        GPIO_InitStructure;
    TIM_TimeBaseInitTypeDef TIM_TimeBaseStructure;
    TIM_OCInitTypeDef       TIM_OCInitStructure;
    uint16_t period;

    RCC_APB2PeriphClockCmd(BEEP_GPIO_CLK | BEEP_TIM_CLK, ENABLE);

    /* PA8 = TIM1_CH1：复用推挽输出，由定时器直接产生方波 */
    GPIO_InitStructure.GPIO_Pin   = BEEP_PIN;
    GPIO_InitStructure.GPIO_Mode  = GPIO_Mode_AF_PP;
    GPIO_InitStructure.GPIO_Speed = GPIO_Speed_50MHz;
    GPIO_Init(BEEP_PORT, &GPIO_InitStructure);

    /* TIM1 时基：72MHz / 2700Hz ≈ 26666 个计数，预分频 0 */
    period = (uint16_t)(SystemCoreClock / BEEP_FREQ_HZ - 1u);
    g_beep_pulse = (uint16_t)((period + 1u) / 2u);

    TIM_TimeBaseStructInit(&TIM_TimeBaseStructure);
    TIM_TimeBaseStructure.TIM_Period        = period;
    TIM_TimeBaseStructure.TIM_Prescaler     = 0;
    TIM_TimeBaseStructure.TIM_ClockDivision = TIM_CKD_DIV1;
    TIM_TimeBaseStructure.TIM_CounterMode   = TIM_CounterMode_Up;
    TIM_TimeBaseInit(BEEP_TIM, &TIM_TimeBaseStructure);

    /* CH1 输出 PWM1，初始 CCR=0 → 0% 占空比，PA8 恒低，上电不响 */
    TIM_OCStructInit(&TIM_OCInitStructure);
    TIM_OCInitStructure.TIM_OCMode      = TIM_OCMode_PWM1;
    TIM_OCInitStructure.TIM_OutputState = TIM_OutputState_Enable;
    TIM_OCInitStructure.TIM_Pulse       = 0;
    TIM_OCInitStructure.TIM_OCPolarity  = TIM_OCPolarity_High;
    TIM_OC1Init(BEEP_TIM, &TIM_OCInitStructure);
    TIM_OC1PreloadConfig(BEEP_TIM, TIM_OCPreload_Enable);
    TIM_ARRPreloadConfig(BEEP_TIM, ENABLE);

    TIM_Cmd(BEEP_TIM, ENABLE);
    TIM_CtrlPWMOutputs(BEEP_TIM, ENABLE);   /* TIM1 是高级定时器，必须开 MOE 才有输出 */
}

/* 蜂鸣器开关：on=1 输出 2.7kHz 50% 方波，on=0 输出低电平（只在 Beep_Task 里调用） */
static void Beep_Set(uint8_t on)
{
    TIM_SetCompare1(BEEP_TIM, on ? g_beep_pulse : 0u);
}

/* 发命令给 Beep_Task（任务里用，可阻塞等待队列有空位） */
static void Beep_SendCmd(uint8_t cmd)
{
    (void)xQueueSend(xBeepQueue, &cmd, portMAX_DELAY);
}

/*--------------------------- 十、RGB 灯驱动（TIM3 硬件 PWM） ---------------------------*/

static void RGB_Init(void)
{
    GPIO_InitTypeDef        GPIO_InitStructure;
    TIM_TimeBaseInitTypeDef TIM_TimeBaseStructure;
    TIM_OCInitTypeDef       TIM_OCInitStructure;

    RCC_APB2PeriphClockCmd(RGB_GPIO_CLK | RGB_AFIO_CLK, ENABLE);
    RCC_APB1PeriphClockCmd(RGB_TIM_CLK, ENABLE);

    /* TIM3 部分重映射：CH2 → PB5(R)，CH3 → PB0(G)，CH4 → PB1(B) */
    GPIO_PinRemapConfig(GPIO_PartialRemap_TIM3, ENABLE);

    GPIO_InitStructure.GPIO_Pin   = RGB_ALL_PIN;
    GPIO_InitStructure.GPIO_Mode  = GPIO_Mode_AF_PP;    /* 复用推挽，交给定时器输出 */
    GPIO_InitStructure.GPIO_Speed = GPIO_Speed_50MHz;
    GPIO_Init(RGB_PORT, &GPIO_InitStructure);

    /* 时基：72MHz / (255+1) = 281.25kHz，8 位 PWM 分辨率 0~255 */
    TIM_TimeBaseStructInit(&TIM_TimeBaseStructure);
    TIM_TimeBaseStructure.TIM_Period        = 255;
    TIM_TimeBaseStructure.TIM_Prescaler     = 0;
    TIM_TimeBaseStructure.TIM_ClockDivision = TIM_CKD_DIV1;
    TIM_TimeBaseStructure.TIM_CounterMode   = TIM_CounterMode_Up;
    TIM_TimeBaseInit(TIM3, &TIM_TimeBaseStructure);

    /* 共阳极 LED：OCPolarity_Low → CCR 越大越亮，CCR=0 全灭 */
    TIM_OCStructInit(&TIM_OCInitStructure);
    TIM_OCInitStructure.TIM_OCMode      = TIM_OCMode_PWM1;
    TIM_OCInitStructure.TIM_OutputState = TIM_OutputState_Enable;
    TIM_OCInitStructure.TIM_Pulse       = 0;
    TIM_OCInitStructure.TIM_OCPolarity  = TIM_OCPolarity_Low;

    TIM_OC2Init(TIM3, &TIM_OCInitStructure);    /* 红 PB5 */
    TIM_OC3Init(TIM3, &TIM_OCInitStructure);    /* 绿 PB0 */
    TIM_OC4Init(TIM3, &TIM_OCInitStructure);    /* 蓝 PB1 */

    TIM_OC2PreloadConfig(TIM3, TIM_OCPreload_Enable);
    TIM_OC3PreloadConfig(TIM3, TIM_OCPreload_Enable);
    TIM_OC4PreloadConfig(TIM3, TIM_OCPreload_Enable);
    TIM_ARRPreloadConfig(TIM3, ENABLE);
    TIM_Cmd(TIM3, ENABLE);
}

/* 输出第 idx 种颜色（0~6） */
static void RGB_SetColor(uint8_t idx)
{
    TIM_SetCompare2(TIM3, (uint16_t)ColorTable[idx][0]);
    TIM_SetCompare3(TIM3, (uint16_t)ColorTable[idx][1]);
    TIM_SetCompare4(TIM3, (uint16_t)ColorTable[idx][2]);
}

/* 三路全灭 */
static void RGB_Off(void)
{
    TIM_SetCompare2(TIM3, 0);
    TIM_SetCompare3(TIM3, 0);
    TIM_SetCompare4(TIM3, 0);
}

/* 发命令给 Led_Task（任务里用） */
static void Led_SendCmd(uint8_t cmd)
{
    (void)xQueueSend(xLedQueue, &cmd, portMAX_DELAY);
}

/*--------------------------- 十一、串口 USART1 ---------------------------*/

static void USART_SendChar(char c)
{
    while (USART_GetFlagStatus(USART_PORT, USART_FLAG_TXE) == RESET)
    {
    }

    USART_SendData(USART_PORT, (uint16_t)(uint8_t)c);
}

static void USART_SendString(const char *s)
{
    while (*s != '\0')
    {
        USART_SendChar(*s);
        s++;
    }
}

/* 带互斥量的串口打印：多个任务都可以调用，不会互相打乱 */
static void Uart_Print(const char *s)
{
    (void)xSemaphoreTake(xUartMutex, portMAX_DELAY);
    USART_SendString(s);
    (void)xSemaphoreGive(xUartMutex);
}

static void USART_SendBanner(void)
{
    USART_SendString("=== STM32F103 FreeRTOS 5-Task Demo ===\r\n");
    USART_SendString("Baud 115200 8-N-1.\r\n");
    USART_SendString("1=LED 7-COLOR ON  2=LED OFF\r\n");
    USART_SendString("3=SOS PLAY  4=BEEP STOP  0=ALL OFF\r\n");
    USART_SendString("KEY1=SOS  KEY2=LED on/off\r\n");
    USART_SendString("DHT11 on PE6: Temp/Humi printed every 2s\r\n");
    USART_SendString("Ready.\r\n");
}

/* 只配置 GPIO 和 USART 本身；接收中断与 NVIC 通道等调度器跑起来后
 * 在 Uart_Task 里由 USART1_EnableRxIrq() 打开（避免调度器启动前进中断） */
static void USART1_Init(void)
{
    GPIO_InitTypeDef  GPIO_InitStructure;
    USART_InitTypeDef USART_InitStructure;

    RCC_APB2PeriphClockCmd(USART_GPIO_CLK | USART_CLK, ENABLE);

    /* PA9 = TX：复用推挽输出 */
    GPIO_InitStructure.GPIO_Pin   = USART_TX_PIN;
    GPIO_InitStructure.GPIO_Mode  = GPIO_Mode_AF_PP;
    GPIO_InitStructure.GPIO_Speed = GPIO_Speed_50MHz;
    GPIO_Init(GPIOA, &GPIO_InitStructure);

    /* PA10 = RX：浮空输入 */
    GPIO_InitStructure.GPIO_Pin  = USART_RX_PIN;
    GPIO_InitStructure.GPIO_Mode = GPIO_Mode_IN_FLOATING;
    GPIO_Init(GPIOA, &GPIO_InitStructure);

    USART_InitStructure.USART_BaudRate            = USART_BAUDRATE;
    USART_InitStructure.USART_WordLength          = USART_WordLength_8b;
    USART_InitStructure.USART_StopBits            = USART_StopBits_1;
    USART_InitStructure.USART_Parity              = USART_Parity_No;
    USART_InitStructure.USART_HardwareFlowControl = USART_HardwareFlowControl_None;
    USART_InitStructure.USART_Mode                = USART_Mode_Rx | USART_Mode_Tx;
    USART_Init(USART_PORT, &USART_InitStructure);

    USART_Cmd(USART_PORT, ENABLE);
}

/* 打开 USART1 接收中断（在 Uart_Task 里、调度器已运行后调用） */
static void USART1_EnableRxIrq(void)
{
    NVIC_InitTypeDef NVIC_InitStructure;

    NVIC_InitStructure.NVIC_IRQChannel                   = USART1_IRQn;
    NVIC_InitStructure.NVIC_IRQChannelPreemptionPriority = IRQ_PRIO_UART;
    NVIC_InitStructure.NVIC_IRQChannelSubPriority        = 0;
    NVIC_InitStructure.NVIC_IRQChannelCmd                = ENABLE;
    NVIC_Init(&NVIC_InitStructure);

    USART_ITConfig(USART_PORT, USART_IT_RXNE, ENABLE);
}

/**
  * @brief  给 stm32f10x_it.c 的 USART1_IRQHandler 调用：收一个字符（中断上下文）
  * @note   只接收 '0'~'4'，其它字符（\r \n 空格等）直接丢掉；
  *         收到的命令放进 xUartRxQueue，由 Uart_Task 处理
  */
void Usart_Rx_Handler(void)
{
    BaseType_t woken = pdFALSE;
    char       ch = (char)USART_ReceiveData(USART_PORT);    /* 读 DR 顺带清 RXNE */

    if ((ch < '0') || (ch > '4'))
    {
        return;
    }

    (void)xQueueSendFromISR(xUartRxQueue, &ch, &woken);
    portYIELD_FROM_ISR(woken);
}

/*--------------------------- 十二、按键（EXTI 中断） ---------------------------*/

static uint8_t  s_idle_k1 = 0;      /* 上电时记下的空闲电平 */
static uint8_t  s_idle_k2 = 0;
static uint32_t s_k1_last = 0;      /* 上次按下的 tick（消抖用） */
static uint32_t s_k2_last = 0;

/* 只配置 GPIO + EXTI；NVIC 通道在 Key_Task 里由 Key_EnableIrq() 打开 */
static void Key_Init(void)
{
    GPIO_InitTypeDef GPIO_InitStructure;
    EXTI_InitTypeDef EXTI_InitStructure;

    RCC_APB2PeriphClockCmd(RCC_APB2Periph_GPIOA | RCC_APB2Periph_GPIOC | RCC_APB2Periph_AFIO, ENABLE);

    GPIO_InitStructure.GPIO_Pin   = KEY1_PIN;
    GPIO_InitStructure.GPIO_Mode  = GPIO_Mode_IN_FLOATING;
    GPIO_InitStructure.GPIO_Speed = GPIO_Speed_50MHz;
    GPIO_Init(KEY1_PORT, &GPIO_InitStructure);

    GPIO_InitStructure.GPIO_Pin   = KEY2_PIN;
    GPIO_Init(KEY2_PORT, &GPIO_InitStructure);

    /* 记下上电时的空闲电平：不管按键是接地还是接 3V3，两种板子都适用 */
    s_idle_k1 = (uint8_t)(GPIO_ReadInputDataBit(KEY1_PORT, KEY1_PIN) ? 1 : 0);
    s_idle_k2 = (uint8_t)(GPIO_ReadInputDataBit(KEY2_PORT, KEY2_PIN) ? 1 : 0);

    GPIO_EXTILineConfig(GPIO_PortSourceGPIOA, GPIO_PinSource0);
    GPIO_EXTILineConfig(GPIO_PortSourceGPIOC, GPIO_PinSource13);

    /* 双边沿触发：在 ISR 里比较当前电平是否偏离空闲电平，偏离=按下，相等=松开 */
    EXTI_InitStructure.EXTI_Line    = EXTI_Line0;
    EXTI_InitStructure.EXTI_Mode    = EXTI_Mode_Interrupt;
    EXTI_InitStructure.EXTI_Trigger = EXTI_Trigger_Rising_Falling;
    EXTI_InitStructure.EXTI_LineCmd = ENABLE;
    EXTI_Init(&EXTI_InitStructure);

    EXTI_InitStructure.EXTI_Line    = EXTI_Line13;
    EXTI_Init(&EXTI_InitStructure);
}

/* 打开 EXTI 的 NVIC 通道（在 Key_Task 里、调度器已运行后调用） */
static void Key_EnableIrq(void)
{
    NVIC_InitTypeDef NVIC_InitStructure;

    EXTI_ClearITPendingBit(EXTI_Line0 | EXTI_Line13);

    NVIC_InitStructure.NVIC_IRQChannelPreemptionPriority = IRQ_PRIO_EXTI;
    NVIC_InitStructure.NVIC_IRQChannelSubPriority        = 0;
    NVIC_InitStructure.NVIC_IRQChannelCmd                = ENABLE;

    NVIC_InitStructure.NVIC_IRQChannel = EXTI0_IRQn;
    NVIC_Init(&NVIC_InitStructure);

    NVIC_InitStructure.NVIC_IRQChannel = EXTI15_10_IRQn;
    NVIC_Init(&NVIC_InitStructure);
}

/**
  * @brief  给 stm32f10x_it.c 的 EXTI0_IRQHandler / EXTI15_10_IRQHandler 调用（中断上下文）
  * @param  key：1 = K1(PA0)，2 = K2(PC13)
  * @note   双边沿都会进来：当前电平 == 空闲电平 说明是松开的那个沿，直接返回；
  *         只有按下的那个沿才发事件，并用 tick 做 20ms 消抖
  */
void Key_EXTI_Handler(uint8_t key)
{
    BaseType_t woken = pdFALSE;
    uint32_t   now;
    uint8_t    lv;
    uint8_t    evt;

    if (key == 1)
    {
        lv = (uint8_t)(GPIO_ReadInputDataBit(KEY1_PORT, KEY1_PIN) ? 1 : 0);
        if (lv == s_idle_k1)
        {
            return;
        }

        now = (uint32_t)xTaskGetTickCountFromISR();
        if ((uint32_t)(now - s_k1_last) < KEY_DEBOUNCE_MS)
        {
            return;
        }
        s_k1_last = now;
        evt = KEY_EVT_K1;
    }
    else
    {
        lv = (uint8_t)(GPIO_ReadInputDataBit(KEY2_PORT, KEY2_PIN) ? 1 : 0);
        if (lv == s_idle_k2)
        {
            return;
        }

        now = (uint32_t)xTaskGetTickCountFromISR();
        if ((uint32_t)(now - s_k2_last) < KEY_DEBOUNCE_MS)
        {
            return;
        }
        s_k2_last = now;
        evt = KEY_EVT_K2;
    }

    (void)xQueueSendFromISR(xKeyQueue, &evt, &woken);
    portYIELD_FROM_ISR(woken);
}

/*--------------------------- 十三、DHT11 打印辅助 ---------------------------*/

static uint8_t DHT11_AppendStr(char *buf, uint8_t pos, const char *s)
{
    while (*s != '\0')
    {
        buf[pos++] = *s;
        s++;
    }
    return pos;
}

static uint8_t DHT11_Append2Digits(char *buf, uint8_t pos, uint8_t v)
{
    buf[pos++] = (char)('0' + v / 10u);
    buf[pos++] = (char)('0' + v % 10u);
    return pos;
}

/*--------------------------- 十四、五个任务 ---------------------------*/

/* Task1：七色灯循环 + 接收开关命令（每 500ms 一个控制节拍，2 拍换一色） */
static void Led_Task(void *pvParameters)
{
    uint8_t cmd;
    uint8_t on    = 0;
    uint8_t idx   = 0;
    uint8_t beats = 0;

    (void)pvParameters;

    RGB_Off();
    g_led_on = 0;

    for (;;)
    {
        if (xQueueReceive(xLedQueue, &cmd, pdMS_TO_TICKS(TICK_MS)) == pdTRUE)
        {
            switch (cmd)
            {
            case LED_CMD_ON:                /* 灯亮：从红色重新开始 */
                on    = 1;
                idx   = 0;
                beats = 0;
                RGB_SetColor(idx);
                g_led_on = 1;
                break;

            case LED_CMD_OFF:               /* 灯灭 */
                on = 0;
                RGB_Off();
                g_led_on = 0;
                break;

            case LED_CMD_TOGGLE:            /* 开关切换 */
                if (on)
                {
                    on = 0;
                    RGB_Off();
                    g_led_on = 0;
                }
                else
                {
                    on    = 1;
                    idx   = 0;
                    beats = 0;
                    RGB_SetColor(idx);
                    g_led_on = 1;
                }
                break;

            default:
                break;
            }
        }
        else if (on)
        {
            /* 500ms 超时到且没有新命令：累加节拍，满 2 拍（1 秒）换下一色 */
            beats++;
            if (beats >= HOLD_BEATS)
            {
                beats = 0;
                idx = (uint8_t)((idx + 1u) % COLOR_COUNT);
                RGB_SetColor(idx);          /* 硬切换，无渐变 */
            }
        }
    }
}

/* Task2：蜂鸣器响应（SOS 莫尔斯节拍） */
static void Beep_Task(void *pvParameters)
{
    uint8_t cmd;
    uint8_t idx     = 0;
    uint8_t playing = 0;

    (void)pvParameters;

    Beep_Set(0);

    for (;;)
    {
        if (!playing)
        {
            /* 空闲：一直阻塞等命令 */
            if (xQueueReceive(xBeepQueue, &cmd, portMAX_DELAY) != pdTRUE)
            {
                continue;
            }

            if (cmd == BEEP_CMD_SOS)
            {
                playing = 1;
                idx = 0;
                Beep_Set(SosTable[0].on);
            }
        }
        else
        {
            /* 播放中：只等当前这一步剩下的毫秒数；期间来命令就立刻处理 */
            if (xQueueReceive(xBeepQueue, &cmd, pdMS_TO_TICKS(SosTable[idx].ms)) == pdTRUE)
            {
                if (cmd == BEEP_CMD_SOS)
                {
                    idx = 0;                /* 从头重播 */
                    Beep_Set(SosTable[0].on);
                }
                else                            /* BEEP_CMD_STOP */
                {
                    playing = 0;
                    Beep_Set(0);
                }
            }
            else
            {
                idx++;
                if (idx >= SOS_STEP_COUNT)
                {
                    playing = 0;                /* 播完，自动停 */
                    Beep_Set(0);
                }
                else
                {
                    Beep_Set(SosTable[idx].on);
                }
            }
        }
    }
}

/* Task3：按键控制（K1 → SOS，K2 → 七色灯开/关） */
static void Key_Task(void *pvParameters)
{
    uint8_t key;
    uint8_t expect_on;

    (void)pvParameters;

    Key_EnableIrq();            /* 调度器已运行，现在开 EXTI 中断才安全 */

    for (;;)
    {
        if (xQueueReceive(xKeyQueue, &key, portMAX_DELAY) == pdTRUE)
        {
            if (key == KEY_EVT_K1)
            {
                Beep_SendCmd(BEEP_CMD_SOS);
                Uart_Print("KEY1: SOS PLAY\r\n");
            }
            else if (key == KEY_EVT_K2)
            {
                expect_on = (uint8_t)(g_led_on ? 0 : 1);
                Led_SendCmd(LED_CMD_TOGGLE);
                if (expect_on)
                {
                    Uart_Print("KEY2: LED ON (7-COLOR)\r\n");
                }
                else
                {
                    Uart_Print("KEY2: LED OFF\r\n");
                }
            }
        }
    }
}

/* Task4：串口控制（'1' 灯亮  '2' 灯灭  '3' SOS  '4' 蜂鸣器停  '0' 全关） */
static void Uart_Task(void *pvParameters)
{
    char ch;

    (void)pvParameters;

    USART1_EnableRxIrq();       /* 调度器已运行，现在开串口接收中断才安全 */

    /* 上电先主动打印一遍提示与命令表 */
    (void)xSemaphoreTake(xUartMutex, portMAX_DELAY);
    USART_SendBanner();
    (void)xSemaphoreGive(xUartMutex);

    for (;;)
    {
        if (xQueueReceive(xUartRxQueue, &ch, portMAX_DELAY) == pdTRUE)
        {
            switch (ch)
            {
            case '1':                       /* 灯亮：七色循环从红开始 */
                Led_SendCmd(LED_CMD_ON);
                Uart_Print("LED ON (7-COLOR)\r\n");
                break;

            case '2':                       /* 灯灭 */
                Led_SendCmd(LED_CMD_OFF);
                Uart_Print("LED OFF\r\n");
                break;

            case '3':                       /* 蜂鸣器：播放一遍 SOS */
                Beep_SendCmd(BEEP_CMD_SOS);
                Uart_Print("SOS PLAY\r\n");
                break;

            case '4':                       /* 蜂鸣器停（同时中止 SOS） */
                Beep_SendCmd(BEEP_CMD_STOP);
                Uart_Print("BEEP STOP\r\n");
                break;

            case '0':                       /* 全部关闭 */
                Led_SendCmd(LED_CMD_OFF);
                Beep_SendCmd(BEEP_CMD_STOP);
                Uart_Print("ALL OFF\r\n");
                break;

            default:
                break;
            }
        }
    }
}

/* Task5：DHT11 温湿度采集，每 2 秒读一次并串口打印 */
#define DHT11_PERIOD_MS     2000u

static void Dht11_Task(void *pvParameters)
{
    DHT11_Data   data;
    DHT11_Status status;
    char         line[56];
    uint8_t      n;

    (void)pvParameters;

    /* 上电等 2 秒再读第一遍（DHT11 上电稳定时间 + 说明书要求间隔 >= 2s） */
    vTaskDelay(pdMS_TO_TICKS(DHT11_PERIOD_MS));

    for (;;)
    {
        /* 单总线读时序是微秒级的：挂起调度器，读完再恢复，防止任务切换打断时序。
         * 这段时间约 25ms（含 20ms 起始拉低），其它任务只是晚 25ms 跑，不影响功能。 */
        vTaskSuspendAll();
        status = DHT11_Read(&data);
        (void)xTaskResumeAll();

        if (status != DHT11_OK)
        {
            switch (status)
            {
            case DHT11_ERR_NO_RESPONSE:
                Uart_Print("DHT11 no response (check PE6 / sensor)\r\n");
                break;

            case DHT11_ERR_TIMEOUT:
                Uart_Print("DHT11 read timeout\r\n");
                break;

            case DHT11_ERR_CHECKSUM:
                Uart_Print("DHT11 checksum error\r\n");
                break;

            default:
                Uart_Print("DHT11 read error\r\n");
                break;
            }
        }
        else if ((data.temp_int > 99u) || (data.humi_int > 99u))
        {
            Uart_Print("DHT11 data invalid\r\n");
        }
        else
        {
            n = DHT11_AppendStr(line, 0, "DHT11 Temp: ");
            if (data.temp_neg)
            {
                line[n++] = '-';            /* 温度低字节 bit7 = 1 表示负温度 */
            }
            n = DHT11_Append2Digits(line, n, data.temp_int);
            line[n++] = '.';
            line[n++] = (char)('0' + data.temp_deci);
            n = DHT11_AppendStr(line, n, " C  Humi: ");
            n = DHT11_Append2Digits(line, n, data.humi_int);
            line[n++] = '.';
            line[n++] = (char)('0' + data.humi_deci);
            n = DHT11_AppendStr(line, n, " %RH\r\n");
            line[n] = '\0';

            Uart_Print(line);
        }

        vTaskDelay(pdMS_TO_TICKS(DHT11_PERIOD_MS));
    }
}

/*--------------------------- 十五、主函数 ---------------------------*/
int main(void)
{
    /* 中断优先级分组：4 位全部用作抢占优先级（FreeRTOS 要求，必须最先设置） */
    NVIC_PriorityGroupConfig(NVIC_PriorityGroup_4);

    /* 1. 先创建队列和互斥量：后面的中断服务程序和任务都要用 */
    xLedQueue    = xQueueCreate(4,  sizeof(uint8_t));
    xBeepQueue   = xQueueCreate(4,  sizeof(uint8_t));
    xKeyQueue    = xQueueCreate(4,  sizeof(uint8_t));
    xUartRxQueue = xQueueCreate(32, sizeof(char));
    xUartMutex   = xSemaphoreCreateMutex();

    /* 2. 外设初始化（调度器还没启动，这里不调用任何会阻塞的 FreeRTOS API） */
    RGB_Init();             /* TIM3 三路硬件 PWM → PB5/PB0/PB1，上电全灭 */
    Beep_Init();            /* TIM1_CH1 PWM → PA8，上电静音 */
    USART1_Init();          /* 115200-8-N-1（接收中断留给 Uart_Task 开） */
    DHT11_Init();           /* PE6 单总线 + TIM4 1us 计时 */
    Key_Init();             /* PA0 / PC13 双边沿 EXTI（NVIC 留给 Key_Task 开） */

    /* 3. 创建五个任务（栈大小单位：字，1 字 = 4 字节） */
    (void)xTaskCreate(Led_Task,   "LED",   128, NULL, 2, NULL);
    (void)xTaskCreate(Beep_Task,  "BEEP",  128, NULL, 3, NULL);
    (void)xTaskCreate(Key_Task,   "KEY",   128, NULL, 4, NULL);
    (void)xTaskCreate(Uart_Task,  "UART",  256, NULL, 4, NULL);
    (void)xTaskCreate(Dht11_Task, "DHT11", 192, NULL, 1, NULL);

    /* 4. 启动调度器（正常情况下不会返回） */
    vTaskStartScheduler();

    while (1)
    {
    }
}

/*--------------------------- 十六、FreeRTOS 钩子函数 ---------------------------*/

/* 堆不够导致 xTaskCreate / xQueueCreate 失败时进这里 */
void vApplicationMallocFailedHook(void)
{
    taskDISABLE_INTERRUPTS();
    for (;;)
    {
    }
}

/* 任务栈溢出时进这里（configCHECK_FOR_STACK_OVERFLOW = 2） */
void vApplicationStackOverflowHook(TaskHandle_t xTask, char *pcTaskName)
{
    (void)xTask;
    (void)pcTaskName;
    taskDISABLE_INTERRUPTS();
    for (;;)
    {
    }
}

/*********************************************END OF FILE**********************/
