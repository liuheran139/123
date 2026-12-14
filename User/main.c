/*============================================================================
 * 工程   ：iSO-STM32（野火「指南者」STM32F103VET6 开发板）
 * 文件   ：main.c
 * 功能   ：按键控制（中断版）
 *           · K1（PA0 / EXTI0）按一下 → 蜂鸣器自动播一遍 SOS（…———…），播完自己停
 *           · K2（PC13 / EXTI13）按一下 → 七色灯亮；再按一下 → 全灭
 *           七色循环：红 → 橙 → 黄 → 绿 → 青 → 蓝 → 紫，每色 1 秒，硬切换无渐变。
 *           · 串口 USART1（PA9/PA10，115200-8-N-1）：上电先打印提示，
 *             之后输入一个字符就回它的十六进制值（两位大写，如 'A' 回 41）；
 *             一次输入多个字符只回最后一位
 *
 * 中断机制说明（和上一版的区别）：
 *   上一版是"主循环里不停读引脚"（轮询）。
 *   这一版把两个按键都接到外部中断上：
 *     PA0  → EXTI0      → EXTI0_IRQHandler
 *     PC13 → EXTI13     → EXTI15_10_IRQHandler
 *   中断在 stm32f10x_it.c 里，中断里只做三件事：清标志、软件消抖、置一个事件标志，
 *   真正的业务（播 SOS / 开关灯）由主循环看到标志后再做——中断尽量短。
 *   另外 SysTick 也开成 1ms 中断，用来给"消抖"和"换色 / SOS 节拍"提供时间基准。
 *
 *   上电时先读一次 PA0 / PC13 的空闲电平，之后只要"电平跟它不一样"就算按下，
 *   所以这块板按键是按下为高还是为低都能识别（上电时别按着键）。
 *
 * 灯：软件 PWM（32 级，一帧约 1.3ms ≈ 760Hz），PB5/PB0/PB1 普通推挽输出，
 *     不用 TIM3、不用重映射。
 * 蜂鸣器：PA8，NPN 三极管驱动，高电平导通；2.5kHz 方波，有源/无源都能响。
 *     方波是嵌在灯的 PWM 帧里翻转的，所以叫的时候灯不闪、不变暗。
 *
 * SOS 莫尔斯节拍（单位 = 150ms）：点=1、划=3，符号间隔=1，字母间隔=3
 *   S = · · ·     O = — — —     S = · · ·     整段约 4.6 秒
 *
 * 硬件接线（对应原理图 LED 页 / 蜂鸣器页 / 按键页）：
 *   D3 公共阳极 —— 3V3；R 阴极 —— R20(470Ω) —— PB5
 *                       G 阴极 —— R24(330Ω) —— PB0
 *                       B 阴极 —— R44(100Ω) —— PB1
 *   BEEP1 —— 3V3 与 Q1(NPN) 集电极；PA8 —R19 1K— 基极
 *   KEY1  —— PA0 ；KEY2 —— PC13
 *   共阳极：引脚输出低电平灯亮，输出高电平灯灭。
 *===========================================================================*/

#include "stm32f10x.h"

/*--------------------------- 一、灯的三根脚 ---------------------------*/
#define RGB_PORT            GPIOB
#define RGB_GPIO_CLK        RCC_APB2Periph_GPIOB

#define RGB_R_PIN           GPIO_Pin_5      /* 红 */
#define RGB_G_PIN           GPIO_Pin_0      /* 绿 */
#define RGB_B_PIN           GPIO_Pin_1      /* 蓝 */
#define RGB_ALL_PIN         (RGB_R_PIN | RGB_G_PIN | RGB_B_PIN)

/*--------------------------- 二、软件 PWM / 节奏参数 ---------------------------*/
#define PWM_STEPS           32      /* 亮度级数 */
#define PWM_STEP_US         40      /* 每级时长(us)，32*40 ≈ 1.3ms 一帧 */

#define HOLD_MS             1000    /* 每色停留时间 */
#define KEY_DEBOUNCE_MS     20      /* 按键消抖窗口 */

/*--------------------------- 三、蜂鸣器 ---------------------------*/
#define BEEP_PORT           GPIOA
#define BEEP_GPIO_CLK       RCC_APB2Periph_GPIOA
#define BEEP_PIN            GPIO_Pin_8      /* NPN 驱动：高电平响，低电平停 */

/* 方波频率：每几个 PWM 步翻转一次。40us * 5 = 200us -> 2.5kHz */
#define BEEP_HALF_STEPS     5

/*--------------------------- 四、按键 ---------------------------*/
#define KEY1_PORT           GPIOA
#define KEY1_PIN            GPIO_Pin_0      /* K1：播 SOS，EXTI0 */
#define KEY2_PORT           GPIOC
#define KEY2_PIN            GPIO_Pin_13     /* K2：七色灯开关，EXTI13 */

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

/*--------------------------- 六、七色表 ---------------------------*/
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

/*--------------------------- 七、运行状态 ---------------------------*/
/* 1ms 计数器：由 stm32f10x_it.c 的 SysTick_Handler → TimingDelay_Decrement 累加 */
volatile uint32_t g_ms = 0;

/* 外部中断里置位、主循环里清除的事件标志 */
volatile uint8_t  g_evt_k1 = 0;     /* K1 按下 */
volatile uint8_t  g_evt_k2 = 0;     /* K2 按下 */

static uint8_t  g_light_on   = 0;   /* 0 灭，1 七色循环 */
static uint8_t  g_color_idx  = 0;   /* 当前颜色号 */
static uint8_t  g_cur_r      = 0;   /* 当前色的 PWM 级数（0~PWM_STEPS） */
static uint8_t  g_cur_g      = 0;
static uint8_t  g_cur_b      = 0;
static uint32_t g_color_t0   = 0;   /* 本颜色开始时刻 */

static uint8_t  g_beep_on    = 0;   /* 1 = 蜂鸣器正在发声 */
static uint8_t  g_beep_div   = 0;
static uint8_t  g_beep_level = 0;

static uint8_t  g_sos_run    = 0;   /* 1 = SOS 正在播 */
static uint8_t  g_sos_idx    = 0;   /* 当前播到第几步 */
static uint32_t g_sos_t0     = 0;   /* 本步骤开始时刻 */

static uint8_t  g_idle_k1    = 0;   /* 上电时 PA0 的空闲电平 */
static uint8_t  g_idle_k2    = 0;   /* 上电时 PC13 的空闲电平 */

static uint32_t g_k1_last    = 0;   /* 上次 K1 事件时刻（消抖用） */
static uint32_t g_k2_last    = 0;   /* 上次 K2 事件时刻 */

/*--------------------------- 八、空转延时 ---------------------------*/
/* 只在初始化和 PWM 分级里用；一帧 40us 的精度不要求很高 */
static void Delay_us(uint32_t us)
{
    volatile uint32_t n;

    while (us--)
    {
        n = 9;
        while (n--)
        {
            __NOP();
        }
    }
}

/*--------------------------- 九、SysTick 1ms 中断 ---------------------------*/
static void SysTick_Init(void)
{
    SysTick_Config(SystemCoreClock / 1000);     /* 72MHz / 1000 = 1ms */
}

/*--------------------------- 十、蜂鸣器 ---------------------------*/
static void Beep_Init(void)
{
    GPIO_InitTypeDef GPIO_InitStructure;

    RCC_APB2PeriphClockCmd(BEEP_GPIO_CLK, ENABLE);

    GPIO_InitStructure.GPIO_Pin   = BEEP_PIN;
    GPIO_InitStructure.GPIO_Mode  = GPIO_Mode_Out_PP;
    GPIO_InitStructure.GPIO_Speed = GPIO_Speed_50MHz;
    GPIO_Init(BEEP_PORT, &GPIO_InitStructure);

    g_beep_level = 0;
    GPIO_ResetBits(BEEP_PORT, BEEP_PIN);        /* 低电平：上电不响 */
}

/* 每个 PWM 步调用一次：该响就按 2.5kHz 翻转 PA8，不该响就压住低电平 */
static void Beep_Tick(void)
{
    if (!g_beep_on)
    {
        if (g_beep_level)
        {
            g_beep_level = 0;
            GPIO_ResetBits(BEEP_PORT, BEEP_PIN);
        }
        return;
    }

    if (++g_beep_div >= BEEP_HALF_STEPS)
    {
        g_beep_div = 0;

        if (g_beep_level)
        {
            g_beep_level = 0;
            GPIO_ResetBits(BEEP_PORT, BEEP_PIN);
        }
        else
        {
            g_beep_level = 1;
            GPIO_SetBits(BEEP_PORT, BEEP_PIN);
        }
    }
}

/*--------------------------- 十一、SOS 播放（毫秒计时） ---------------------------*/
static void Sos_Start(void)
{
    g_sos_idx = 0;
    g_sos_run = 1;
    g_beep_on = SosTable[0].on;
    g_sos_t0  = g_ms;
}

static void Sos_Service(void)
{
    if (!g_sos_run)
    {
        return;
    }

    if ((uint32_t)(g_ms - g_sos_t0) < SosTable[g_sos_idx].ms)
    {
        return;
    }

    g_sos_idx++;

    if (g_sos_idx >= SOS_STEP_COUNT)
    {
        g_sos_run = 0;                          /* 播完，停 */
        g_beep_on = 0;
    }
    else
    {
        g_beep_on = SosTable[g_sos_idx].on;
        g_sos_t0  = g_ms;
    }
}

/*--------------------------- 十二、RGB 引脚与亮度 ---------------------------*/
static void RGB_Init(void)
{
    GPIO_InitTypeDef GPIO_InitStructure;

    RCC_APB2PeriphClockCmd(RGB_GPIO_CLK, ENABLE);

    GPIO_InitStructure.GPIO_Pin   = RGB_ALL_PIN;
    GPIO_InitStructure.GPIO_Mode  = GPIO_Mode_Out_PP;   /* 普通推挽，不接定时器 */
    GPIO_InitStructure.GPIO_Speed = GPIO_Speed_50MHz;
    GPIO_Init(RGB_PORT, &GPIO_InitStructure);

    GPIO_SetBits(RGB_PORT, RGB_ALL_PIN);                /* 全高 -> 共阳全灭 */
}

/* 把第 idx 种颜色换算成 PWM 级数（0~255 -> 0~PWM_STEPS） */
static void RGB_LoadColor(uint8_t idx)
{
    g_cur_r = (uint8_t)((uint16_t)ColorTable[idx][0] * PWM_STEPS / 255u);
    g_cur_g = (uint8_t)((uint16_t)ColorTable[idx][1] * PWM_STEPS / 255u);
    g_cur_b = (uint8_t)((uint16_t)ColorTable[idx][2] * PWM_STEPS / 255u);
}

/* 输出一帧 PWM，共阳极：输出低电平 = 点亮；每一步顺便推进蜂鸣器方波 */
static void RGB_Frame(uint8_t r, uint8_t g, uint8_t b)
{
    uint8_t s;

    for (s = 1; s <= PWM_STEPS; s++)
    {
        if (s <= r) { GPIO_ResetBits(RGB_PORT, RGB_R_PIN); }
        else        { GPIO_SetBits  (RGB_PORT, RGB_R_PIN); }

        if (s <= g) { GPIO_ResetBits(RGB_PORT, RGB_G_PIN); }
        else        { GPIO_SetBits  (RGB_PORT, RGB_G_PIN); }

        if (s <= b) { GPIO_ResetBits(RGB_PORT, RGB_B_PIN); }
        else        { GPIO_SetBits  (RGB_PORT, RGB_B_PIN); }

        Beep_Tick();

        Delay_us(PWM_STEP_US);
    }
}

/*--------------------------- 十三、按键：外部中断 ---------------------------*/
static void Key_Init(void)
{
    GPIO_InitTypeDef GPIO_InitStructure;
    EXTI_InitTypeDef EXTI_InitStructure;
    NVIC_InitTypeDef NVIC_InitStructure;

    /* PA0、PC13 输入；EXTI 要用 AFIO 时钟 */
    RCC_APB2PeriphClockCmd(RCC_APB2Periph_GPIOA | RCC_APB2Periph_GPIOC | RCC_APB2Periph_AFIO, ENABLE);

    GPIO_InitStructure.GPIO_Pin   = KEY1_PIN;
    GPIO_InitStructure.GPIO_Mode  = GPIO_Mode_IN_FLOATING;  /* 板上有上/下拉电阻 */
    GPIO_InitStructure.GPIO_Speed = GPIO_Speed_50MHz;
    GPIO_Init(KEY1_PORT, &GPIO_InitStructure);

    GPIO_InitStructure.GPIO_Pin   = KEY2_PIN;
    GPIO_Init(KEY2_PORT, &GPIO_InitStructure);

    /* 先记下空闲电平，再开中断，避免上电瞬间被电平变化误触发 */
    Delay_us(2000);
    g_idle_k1 = (GPIO_ReadInputDataBit(KEY1_PORT, KEY1_PIN) ? 1 : 0);
    g_idle_k2 = (GPIO_ReadInputDataBit(KEY2_PORT, KEY2_PIN) ? 1 : 0);

    g_k1_last = g_ms;
    g_k2_last = g_ms;

    /* 把 PA0 映射到 EXTI0，PC13 映射到 EXTI13 */
    GPIO_EXTILineConfig(GPIO_PortSourceGPIOA, GPIO_PinSource0);
    GPIO_EXTILineConfig(GPIO_PortSourceGPIOC, GPIO_PinSource13);

    /* 上升沿、下降沿都触发：按下和松开都进中断，由中断里比较电平判断"哪一下是按下" */
    EXTI_InitStructure.EXTI_Mode    = EXTI_Mode_Interrupt;
    EXTI_InitStructure.EXTI_Trigger = EXTI_Trigger_Rising_Falling;
    EXTI_InitStructure.EXTI_LineCmd = ENABLE;

    EXTI_InitStructure.EXTI_Line = EXTI_Line0;
    EXTI_Init(&EXTI_InitStructure);

    EXTI_InitStructure.EXTI_Line = EXTI_Line13;
    EXTI_Init(&EXTI_InitStructure);

    /* NVIC：2 位抢占 + 2 位子优先级 */
    NVIC_PriorityGroupConfig(NVIC_PriorityGroup_2);

    NVIC_InitStructure.NVIC_IRQChannel = EXTI0_IRQn;
    NVIC_InitStructure.NVIC_IRQChannelPreemptionPriority = 1;
    NVIC_InitStructure.NVIC_IRQChannelSubPriority        = 0;
    NVIC_InitStructure.NVIC_IRQChannelCmd                = ENABLE;
    NVIC_Init(&NVIC_InitStructure);

    NVIC_InitStructure.NVIC_IRQChannel = EXTI15_10_IRQn;
    NVIC_InitStructure.NVIC_IRQChannelSubPriority = 1;
    NVIC_Init(&NVIC_InitStructure);
}

/**
  * @brief  给 stm32f10x_it.c 的中断服务函数调用
  * @param  key: 1 = K1(PA0)，2 = K2(PC13)
  * @note   中断里只做消抖和置标志，业务留给主循环
  */
void Key_EXTI_Handler(uint8_t key)
{
    uint32_t now = g_ms;
    uint8_t  lv;

    if (key == 1)
    {
        if ((uint32_t)(now - g_k1_last) < KEY_DEBOUNCE_MS)
        {
            return;
        }
        g_k1_last = now;

        lv = (GPIO_ReadInputDataBit(KEY1_PORT, KEY1_PIN) ? 1 : 0);
        if (lv != g_idle_k1)
        {
            g_evt_k1 = 1;
        }
    }
    else
    {
        if ((uint32_t)(now - g_k2_last) < KEY_DEBOUNCE_MS)
        {
            return;
        }
        g_k2_last = now;

        lv = (GPIO_ReadInputDataBit(KEY2_PORT, KEY2_PIN) ? 1 : 0);
        if (lv != g_idle_k2)
        {
            g_evt_k2 = 1;
        }
    }
}

/* 主循环里处理中断留下的事件 */
static void Key_Process(void)
{
    if (g_evt_k1)
    {
        g_evt_k1 = 0;
        Sos_Start();                                /* K1：播一遍 SOS */
    }

    if (g_evt_k2)
    {
        g_evt_k2 = 0;
        g_light_on  = (uint8_t)(g_light_on ? 0 : 1);
        g_color_idx = 0;
        RGB_LoadColor(0);
        g_color_t0  = g_ms;
    }
}

/* 换色：每 HOLD_MS 换一色，用累加保证节奏均匀 */
static void Color_Service(void)
{
    if (!g_light_on)
    {
        return;
    }

    if ((uint32_t)(g_ms - g_color_t0) >= HOLD_MS)
    {
        g_color_t0 += HOLD_MS;
        g_color_idx = (uint8_t)((g_color_idx + 1) % COLOR_COUNT);
        RGB_LoadColor(g_color_idx);
    }
}

/*--------------------------- 十四、串口 USART1：字符回显 ---------------------------*/
#define USART_PORT          USART1
#define USART_CLK           RCC_APB2Periph_USART1
#define USART_GPIO_CLK      RCC_APB2Periph_GPIOA
#define USART_TX_PIN        GPIO_Pin_9      /* PA9  → USART1_TX */
#define USART_RX_PIN        GPIO_Pin_10     /* PA10 → USART1_RX */
#define USART_BAUDRATE      115200

/* 回显格式：0 = 原字符，1 = 十六进制（'A'→41），2 = 十进制数值（'A'→65） */
#define ECHO_FORMAT         1

/* 单字符回显：只保留最后一次收到的那个字符，串着发也只回最后一位 */
static volatile char     g_rx_ch    = 0;   /* 最后一次收到的字符 */
static volatile uint8_t  g_rx_flag  = 0;   /* 1 = 有一个待回显的字符 */
static volatile uint32_t g_rx_ms    = 0;   /* 最后一个字符到达的时刻 */
static volatile uint32_t g_rx_total = 0;   /* 一共收到多少字节 */
static volatile uint32_t g_rx_merged = 0;  /* 有多少次是"多字符合成一次" */

/* 阻塞发一个字符：只在初始化打印提示时用 */
static void USART_SendChar(char c)
{
    while (USART_GetFlagStatus(USART_PORT, USART_FLAG_TXE) == RESET)
    {
    }

    USART_SendData(USART_PORT, (uint16_t)(uint8_t)c);
}

/* 阻塞发一个字符串：上电 banner 用，进了主循环就不再调用 */
static void USART_SendString(const char *s)
{
    while (*s != '\0')
    {
        USART_SendChar(*s);
        s++;
    }
}

/* 以十六进制回显一个字节：两位大写 + 回车换行，比如 'A' 回 "41" */
static void USART_SendHexByte(uint8_t v)
{
    static const char hexTab[] = "0123456789ABCDEF";

    USART_SendChar(hexTab[(v >> 4) & 0x0F]);
    USART_SendChar(hexTab[v & 0x0F]);
    USART_SendChar('\r');
    USART_SendChar('\n');
}

/* 以十进制回显一个字节的数值：'5' 回 "53"，'A' 回 "65" */
static void USART_SendDecByte(uint8_t v)
{
    char    buf[4];
    uint8_t n = 0;
    uint8_t i;

    if (v >= 100)
    {
        buf[n] = (char)('0' + v / 100);
        n++;
        v = (uint8_t)(v % 100);
    }

    if ((n != 0) || (v >= 10))
    {
        buf[n] = (char)('0' + v / 10);
        n++;
        v = (uint8_t)(v % 10);
    }

    buf[n] = (char)('0' + v);
    n++;

    for (i = 0; i < n; i++)
    {
        USART_SendChar(buf[i]);
    }

    USART_SendChar('\r');
    USART_SendChar('\n');
}

/* 提示语：上电打一次，之后空闲满 5 秒再补一次，保证任何时候打开串口都能看到 */
#define BANNER_IDLE_MS      5000

/* 按 ECHO_FORMAT 选格式，把这一位发出去 */
static void USART_EchoOne(char ch)
{
    uint8_t v = (uint8_t)ch;

    if (ECHO_FORMAT == 0)
    {
        USART_SendChar(ch);
        USART_SendChar('\r');
        USART_SendChar('\n');
    }
    else if (ECHO_FORMAT == 1)
    {
        USART_SendHexByte(v);
    }
    else
    {
        USART_SendDecByte(v);
    }
}

static void USART_SendBanner(void)
{
    USART_SendString("=== STM32F103 USART1 RXNE interrupt echo ===\r\n");
    USART_SendString("Baud 115200 8-N-1. Type a char, MCU echoes it.\r\n");
    USART_SendString("Ready.\r\n");
}

static void USART1_Init(void)
{
    GPIO_InitTypeDef  GPIO_InitStructure;
    USART_InitTypeDef USART_InitStructure;
    NVIC_InitTypeDef  NVIC_InitStructure;

    /* USART1 和 PA9/PA10 都挂 APB2 */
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

    /* 只开"收到一个字节"中断；发送不用中断，主循环查 TXE */
    USART_ITConfig(USART_PORT, USART_IT_RXNE, ENABLE);

    NVIC_InitStructure.NVIC_IRQChannel                   = USART1_IRQn;
    NVIC_InitStructure.NVIC_IRQChannelPreemptionPriority = 2;   /* 比按键(1)低 */
    NVIC_InitStructure.NVIC_IRQChannelSubPriority        = 0;
    NVIC_InitStructure.NVIC_IRQChannelCmd                = ENABLE;
    NVIC_Init(&NVIC_InitStructure);

    USART_Cmd(USART_PORT, ENABLE);

    USART_SendBanner();     /* 上电先打一遍提示 */
}

/**
  * @brief  给 stm32f10x_it.c 的 USART1_IRQHandler 调用：收一个字符
  * @note   中断里只记录，不发送；后到的字符会覆盖前一个，
  *         所以一串字符连着来，最后留下的就是"最后一位"
  */
void Usart_Rx_Handler(void)
{
    char ch = (char)USART_ReceiveData(USART_PORT);   /* 读 DR 顺带清 RXNE */

    g_rx_total++;

    if (g_rx_flag != 0)          /* 上一个还没发走又来新的：算一次多字符 */
    {
        g_rx_merged++;
    }

    g_rx_ch   = ch;              /* 覆盖式保存：只剩最后一个 */
    g_rx_flag = 1;
    g_rx_ms   = g_ms;
}

/* 主循环里回显：等这一串字符收完，只把最后一个字符回出去 */
static void Usart_Echo_Service(void)
{
    if (g_rx_flag == 0)
    {
        return;
    }

    /* 先等 3ms 静默：115200 下一个字节约 87us，3ms 内没新字符说明这一串收完了 */
    if ((uint32_t)(g_ms - g_rx_ms) < 3u)
    {
        return;
    }

    USART_EchoOne(g_rx_ch);      /* 只回最后一位，格式由 ECHO_FORMAT 决定 */

    g_rx_flag = 0;
}

/* 空闲满 5 秒就把提示语再打一遍：这样你任何时候打开串口，5 秒内都能看到 */
static void Usart_Banner_Service(void)
{
    if ((uint32_t)(g_ms - g_rx_ms) < BANNER_IDLE_MS)
    {
        return;
    }

    g_rx_ms = g_ms;             /* 借用同一个时间戳，再等 5 秒 */
    USART_SendBanner();
}

/*--------------------------- 十五、主函数 ---------------------------*/
int main(void)
{
    SysTick_Init();         /* 先起 1ms 时基，按键消抖和节拍都靠它 */
    Beep_Init();            /* PA8 低电平，上电不响 */
    RGB_Init();             /* 三脚推挽输出，先全灭 */
    Key_Init();             /* 配置 EXTI0 / EXTI13 并开中断 */
    USART1_Init();          /* 串口 115200，8-N-1，开接收中断 */

    while (1)
    {
        /* 一帧软件 PWM：灯开着就输出当前色，关着就输出全黑
         * （关灯时也要跑，这样蜂鸣器方波和计时不会停） */
        if (g_light_on)
        {
            RGB_Frame(g_cur_r, g_cur_g, g_cur_b);
        }
        else
        {
            RGB_Frame(0, 0, 0);
        }

        Key_Process();      /* 处理按键中断留下的事件 */
        Sos_Service();      /* 推进 SOS 节拍 */
        Color_Service();    /* 到点换色 */
        Usart_Echo_Service();   /* 收到字符：单字符回一个，多字符只回最后一位 */
        Usart_Banner_Service(); /* 空闲 5 秒补打一次提示语 */
    }
}

/*--------------------------- 十五、给 stm32f10x_it.c 用 ---------------------------*/
/* SysTick 中断每 1ms 调一次：只累加毫秒计数 */
void TimingDelay_Decrement(void)
{
    g_ms++;
}

/*********************************************END OF FILE**********************/
