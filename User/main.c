/*============================================================================
 * 工程   ：iSO-STM32（野火「指南者」STM32F103VET6 开发板）
 * 文件   ：main.c
 * 功能   ：SysTick 500ms 控制节拍 + 串口上位机控制（七色循环灯 + SOS 蜂鸣器）
 *          + DHT11 温湿度采集，串口调试助手每 2 秒显示一次温度（附湿度）
 *
 * 控制协议（USART1，115200-8-N-1，字符命令，可以带 \r\n）：
 *   '1' → 灯亮：RGB 七色循环
 *           红 → 橙 → 黄 → 绿 → 青 → 蓝 → 紫，每色 1 秒（2 个 500ms 节拍），
 *           硬切换无渐变，循环往复；亮灯期间再发 '1' 从红色重新开始
 *   '2' → 灯灭（停止七色循环）
 *   '3' → 蜂鸣器播放一遍 SOS（…———…），播完自动停；
 *           播放中再发 '3' 从头重播
 *   '4' → 蜂鸣器停（SOS 播放中立即中止）
 *   '0' → 全部关闭（灯灭 + 蜂鸣器停）
 *   其它字符（包括回车换行、空格）一律忽略。
 *   每条有效命令执行后，下位机回一条状态字符串，方便上位机确认。
 *
 * 时序机制：
 *   SysTick 配成 1ms 中断（SysTick_Config(SystemCoreClock / 1000)），
 *   在 stm32f10x_it.c 的 SysTick_Handler → TimingDelay_Decrement() 里累加：
 *     · 每累计 500ms 置一次 g_tick_500ms（500ms 控制节拍）；
 *     · g_ms 毫秒计数供 SOS 的 150ms 莫尔斯节拍使用。
 *   为什么要 1ms 时基：SOS 的点/划是 150ms/450ms，七色灯也要软件 PWM，
 *   直接用 500ms 中断无法满足这两种更细的节奏；所以底层 1ms，控制节拍 500ms。
 *
 *   主循环每个 500ms 节拍调用一次 Control_Service()：
 *     · 执行串口收到并排队的命令；
 *     · 推动一次七色循环换色（每 2 个节拍换一色 = 1 秒）。
 *   因此串口命令从收到到生效最多延迟一个 500ms 节拍。
 *
 * 硬件接线（对应原理图）：
 *   RGB 共阳 LED：R → PB5，G → PB0，B → PB1（低电平点亮，高电平熄灭）
 *   蜂鸣器     ：PA8（NPN 三极管驱动，高电平导通；TIM1_CH1 硬件 PWM 2.7kHz）
 *   串口 USART1：PA9 = TX，PA10 = RX，经 CH340 接电脑 USB 转串口
 *   DHT11      ：DATA → PE6（板载温湿度接口，模块带 4.7k 上拉）
 *
 * DHT11 显示：
 *   上电等 2 秒后开始采集，之后每 2 秒读一次（说明书要求间隔 >= 2s），
 *   校验通过后向 USART1 输出一行，例如：
 *     DHT11 Temp: 25.0 C  Humi: 45.0 %RH
 *   调试助手选 115200-8-N-1，直接看文本即可。读取失败会输出相应错误行。
 *   单总线微秒计时用 TIM4 自由计数（1MHz），不用软件延时循环，时序更稳。
 *
 * 灯：软件 PWM（32 级，一帧约 1.3ms ≈ 760Hz），PB5/PB0/PB1 普通推挽输出，
 *     不用 TIM3、不用重映射。
 * 蜂鸣器：PA8 = TIM1_CH1，硬件 PWM 输出 2.7kHz、50% 占空比方波；
 *         响（g_beep_on=1）时开 50% 占空比，停时 CCR=0 输出低电平。
 *         硬件方波不占 CPU，有源/无源蜂鸣器都能可靠发声（软件延时翻转不可靠）。
 *
 * SOS 莫尔斯节拍（单位 = 150ms）：点=1、划=3，符号间隔=1，字母间隔=3
 *   S = · · ·     O = — — —     S = · · ·     整段约 4.6 秒
 *===========================================================================*/

#include "stm32f10x.h"
#include "bsp_dht11.h"

/*--------------------------- 一、灯的三根脚 ---------------------------*/
#define RGB_PORT            GPIOB
#define RGB_GPIO_CLK        RCC_APB2Periph_GPIOB

#define RGB_R_PIN           GPIO_Pin_5      /* 红 */
#define RGB_G_PIN           GPIO_Pin_0      /* 绿 */
#define RGB_B_PIN           GPIO_Pin_1      /* 蓝 */
#define RGB_ALL_PIN         (RGB_R_PIN | RGB_G_PIN | RGB_B_PIN)

/*--------------------------- 二、软件 PWM / 七色循环参数 ---------------------------*/
#define PWM_STEPS           32      /* 亮度级数 */
#define PWM_STEP_US         40      /* 每级时长(us)，32*40 ≈ 1.3ms 一帧 */

#define TICK_MS             500     /* 控制节拍：500ms */
#define HOLD_BEATS          2       /* 每色保持 2 个节拍 = 1000ms */

/*--------------------------- 三、蜂鸣器（TIM1_CH1 → PA8） ---------------------------*/
#define BEEP_PORT           GPIOA
#define BEEP_GPIO_CLK       RCC_APB2Periph_GPIOA
#define BEEP_PIN            GPIO_Pin_8      /* PA8 = TIM1_CH1 默认复用，无需重映射 */

#define BEEP_TIM            TIM1
#define BEEP_TIM_CLK        RCC_APB2Periph_TIM1
#define BEEP_FREQ_HZ        2700u           /* 发声方波频率 2.7kHz（常见蜂鸣器谐振点附近） */

/*--------------------------- 四、SOS 节拍表 ---------------------------*/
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

/*--------------------------- 五、七色表 ---------------------------*/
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

/*--------------------------- 六、命令队列 ---------------------------*/
#define CMD_BUF_SIZE        8               /* 最多缓存 8 条待执行命令 */

static volatile char     g_cmd_buf[CMD_BUF_SIZE];
static volatile uint8_t  g_cmd_head = 0;    /* 写指针：只在串口中断里改 */
static volatile uint8_t  g_cmd_tail = 0;    /* 读指针：只在主循环 500ms 节拍里改 */

/*--------------------------- 七、运行状态 ---------------------------*/
/* 1ms 计数器：由 stm32f10x_it.c 的 SysTick_Handler → TimingDelay_Decrement 累加 */
volatile uint32_t g_ms = 0;
/* 500ms 控制节拍：每 500ms 置 1，主循环清 0 后执行 Control_Service() */
volatile uint8_t  g_tick_500ms = 0;

static uint8_t  g_light_on    = 0;   /* 0 灭，1 七色循环 */
static uint8_t  g_color_idx   = 0;   /* 当前颜色号 */
static uint8_t  g_color_beats = 0;   /* 当前颜色已保持的 500ms 节拍数 */
static uint8_t  g_cur_r       = 0;   /* 当前色的 PWM 级数（0~PWM_STEPS） */
static uint8_t  g_cur_g       = 0;
static uint8_t  g_cur_b       = 0;

static uint8_t  g_beep_on    = 0;   /* 1 = 蜂鸣器正在发声，0 = 静音 */
static uint16_t g_beep_pulse = 0;   /* 响时 CCR1 比较值（50% 占空比） */

static uint8_t  g_sos_run    = 0;   /* 1 = SOS 正在播 */
static uint8_t  g_sos_idx    = 0;   /* 当前播到第几步 */
static uint32_t g_sos_t0     = 0;   /* 本步骤开始时刻 */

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

/*--------------------------- 九、SysTick 1ms 时基 → 500ms 控制节拍 ---------------------------*/
static void SysTick_Init(void)
{
    SysTick_Config(SystemCoreClock / 1000);     /* 72MHz / 1000 = 1ms */
}

/*--------------------------- 十、蜂鸣器 ---------------------------*/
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

/* 蜂鸣器开关：on=1 输出 2.7kHz 50% 方波，on=0 输出低电平 */
static void Beep_Set(uint8_t on)
{
    g_beep_on = (uint8_t)(on ? 1 : 0);
    TIM_SetCompare1(BEEP_TIM, g_beep_on ? g_beep_pulse : 0u);
}

/*--------------------------- 十一、SOS 播放（毫秒计时） ---------------------------*/
static void Sos_Start(void)
{
    g_sos_idx = 0;
    g_sos_run = 1;
    Beep_Set(SosTable[0].on);
    g_sos_t0  = g_ms;
}

/* 立刻停止 SOS（'4' 或 '0' 命令用），蜂鸣器同步静音 */
static void Sos_Stop(void)
{
    g_sos_run = 0;
    Beep_Set(0);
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
        Beep_Set(0);
    }
    else
    {
        Beep_Set(SosTable[g_sos_idx].on);
        g_sos_t0  = g_ms;
    }
}

/*--------------------------- 十二、RGB 引脚与七色亮度 ---------------------------*/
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

/* 输出一帧 PWM，共阳极：输出低电平 = 点亮；蜂鸣器由 TIM1 硬件 PWM 独立驱动 */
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

        Delay_us(PWM_STEP_US);
    }
}

/*--------------------------- 十三、串口 USART1 ---------------------------*/
#define USART_PORT          USART1
#define USART_CLK           RCC_APB2Periph_USART1
#define USART_GPIO_CLK      RCC_APB2Periph_GPIOA
#define USART_TX_PIN        GPIO_Pin_9      /* PA9  → USART1_TX */
#define USART_RX_PIN        GPIO_Pin_10     /* PA10 → USART1_RX */
#define USART_BAUDRATE      115200

/* 阻塞发一个字符：回状态字符串时用，字数很少，耗时可忽略 */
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

static void USART_SendBanner(void)
{
    USART_SendString("=== STM32F103 USART1 + SysTick 500ms control ===\r\n");
    USART_SendString("Baud 115200 8-N-1.\r\n");
    USART_SendString("1=LED 7-COLOR ON  2=LED OFF\r\n");
    USART_SendString("3=SOS PLAY  4=BEEP STOP  0=ALL OFF\r\n");
    USART_SendString("FW3: buzzer = TIM1_CH1 PWM 2.7kHz\r\n");
    USART_SendString("DHT11 on PE6: Temp/Humi printed every 2s\r\n");
    USART_SendString("Ready.\r\n");
}

static void USART1_Init(void)
{
    GPIO_InitTypeDef  GPIO_InitStructure;
    USART_InitTypeDef USART_InitStructure;
    NVIC_InitTypeDef  NVIC_InitStructure;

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

    NVIC_PriorityGroupConfig(NVIC_PriorityGroup_2);

    NVIC_InitStructure.NVIC_IRQChannel                   = USART1_IRQn;
    NVIC_InitStructure.NVIC_IRQChannelPreemptionPriority = 1;
    NVIC_InitStructure.NVIC_IRQChannelSubPriority        = 0;
    NVIC_InitStructure.NVIC_IRQChannelCmd                = ENABLE;
    NVIC_Init(&NVIC_InitStructure);

    USART_Cmd(USART_PORT, ENABLE);

    USART_SendBanner();     /* 上电先打一遍提示与命令表 */
}

/**
  * @brief  给 stm32f10x_it.c 的 USART1_IRQHandler 调用：收一个字符
  * @note   只接收 '0'~'4'，其它字符（\r \n 空格等）直接丢掉；
  *         收到的命令进队列，等 500ms 控制节拍到了再统一执行
  */
void Usart_Rx_Handler(void)
{
    char    ch = (char)USART_ReceiveData(USART_PORT);   /* 读 DR 顺带清 RXNE */
    uint8_t next;

    if ((ch < '0') || (ch > '4'))
    {
        return;
    }

    next = (uint8_t)((g_cmd_head + 1u) % CMD_BUF_SIZE);

    if (next != g_cmd_tail)         /* 队列没满才收，满了丢弃新命令 */
    {
        g_cmd_buf[g_cmd_head] = ch;
        g_cmd_head = next;
    }
}

/* 从队列取一条命令：有返回 1，没有返回 0 */
static uint8_t Cmd_Pop(char *out)
{
    if (g_cmd_tail == g_cmd_head)
    {
        return 0;
    }

    *out = (char)g_cmd_buf[g_cmd_tail];
    g_cmd_tail = (uint8_t)((g_cmd_tail + 1u) % CMD_BUF_SIZE);
    return 1;
}

/*--------------------------- 十四、DHT11 采集与串口显示 ---------------------------*/
/* 驱动本体在 User/dht11/bsp_dht11.c（PE6 单总线 + TIM4 1us 计时），
 * 这里每 2 秒调用一次 DHT11_Read()，把结果格式化后通过 USART1 发到调试助手。
 * 输出示例：DHT11 Temp: 25.0 C  Humi: 45.0 %RH
 * 读取失败时按 DHT11_Read() 的返回值打印原因。
 */
#define DHT11_PERIOD_MS     2000u       /* 采样周期 >= 2s（说明书要求） */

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

static void DHT11_Service(void)
{
    DHT11_Data   data;
    DHT11_Status status;
    char         line[56];
    uint8_t      n = 0;

    status = DHT11_Read(&data);

    if (status != DHT11_OK)
    {
        switch (status)
        {
        case DHT11_ERR_NO_RESPONSE:
            USART_SendString("DHT11 no response (check PE6 / sensor)\r\n");
            break;

        case DHT11_ERR_TIMEOUT:
            USART_SendString("DHT11 read timeout\r\n");
            break;

        case DHT11_ERR_CHECKSUM:
            USART_SendString("DHT11 checksum error\r\n");
            break;

        default:
            USART_SendString("DHT11 read error\r\n");
            break;
        }
        return;
    }

    if ((data.temp_int > 99u) || (data.humi_int > 99u))
    {
        USART_SendString("DHT11 data invalid\r\n");
        return;
    }

    n = DHT11_AppendStr(line, n, "DHT11 Temp: ");
    if (data.temp_neg)
    {
        line[n++] = '-';                    /* 温度低字节 bit7 = 1 表示负温度 */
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
    USART_SendString(line);
}

/*--------------------------- 十五、500ms 控制服务 ---------------------------*/
static void Control_Service(void)
{
    char    cmd;
    uint8_t lit_started = 0;

    /* 1. 执行本拍之前串口收到的命令 */
    while (Cmd_Pop(&cmd))
    {
        switch (cmd)
        {
        case '1':                       /* 灯亮：七色循环从红开始 */
            g_light_on    = 1;
            g_color_idx   = 0;
            g_color_beats = 0;
            RGB_LoadColor(0);
            lit_started   = 1;
            USART_SendString("LED ON (7-COLOR)\r\n");
            break;

        case '2':                       /* 灯灭 */
            g_light_on = 0;
            USART_SendString("LED OFF\r\n");
            break;

        case '3':                       /* 蜂鸣器：播放一遍 SOS */
            Sos_Start();
            USART_SendString("SOS PLAY\r\n");
            break;

        case '4':                       /* 蜂鸣器停（同时中止 SOS） */
            Sos_Stop();
            USART_SendString("BEEP STOP\r\n");
            break;

        case '0':                       /* 全部关闭 */
            g_light_on = 0;
            Sos_Stop();
            USART_SendString("ALL OFF\r\n");
            break;

        default:
            break;
        }
    }

    /* 2. 七色循环换色：每 HOLD_BEATS 个 500ms 节拍换一色（2 拍 = 1 秒） */
    if (g_light_on && !lit_started)
    {
        g_color_beats++;

        if (g_color_beats >= HOLD_BEATS)
        {
            g_color_beats = 0;
            g_color_idx   = (uint8_t)((g_color_idx + 1u) % COLOR_COUNT);
            RGB_LoadColor(g_color_idx);
        }
    }
}

/*--------------------------- 十六、主函数 ---------------------------*/
int main(void)
{
    uint32_t dht_last_ms = 0;   /* 上次 DHT11 采样时刻（上电 2s 后第一次读） */

    RGB_Init();             /* PB5/PB0/PB1 推挽输出，上电全灭 */
    Beep_Init();            /* PA8 = TIM1_CH1 PWM，初始 0% 不响 */
    USART1_Init();          /* 串口 115200 8-N-1，开接收中断，打提示 */
    DHT11_Init();           /* PE6 单总线 + TIM4 1us 计时 */
    SysTick_Init();         /* 1ms 时基，累计 500ms 产生一次控制节拍 */

    while (1)
    {
        /* 一帧软件 PWM：灯开着输出当前色，关着输出全黑
         * （关灯时也要跑，这样主循环节拍均匀，SOS 计时和命令响应不受影响） */
        if (g_light_on)
        {
            RGB_Frame(g_cur_r, g_cur_g, g_cur_b);
        }
        else
        {
            RGB_Frame(0, 0, 0);
        }

        /* 每 2 秒采集一次 DHT11，把温度（附湿度）打印到串口调试助手 */
        if ((uint32_t)(g_ms - dht_last_ms) >= DHT11_PERIOD_MS)
        {
            dht_last_ms = g_ms;
            DHT11_Service();
        }

        /* 500ms 控制节拍到：执行串口命令 + 推进一步七色循环 */
        if (g_tick_500ms)
        {
            g_tick_500ms = 0;
            Control_Service();
        }

        /* SOS 莫尔斯节拍按 1ms 毫秒计数推进（点 150ms / 划 450ms） */
        Sos_Service();
    }
}

/*--------------------------- 十七、给 stm32f10x_it.c 用 ---------------------------*/
/* SysTick 中断每 1ms 调一次：累加毫秒计数，并每 500 次产生一个 500ms 控制节拍 */
void TimingDelay_Decrement(void)
{
    static uint16_t ms_in_beat = 0;

    g_ms++;

    if (++ms_in_beat >= TICK_MS)
    {
        ms_in_beat   = 0;
        g_tick_500ms = 1;
    }
}

/*********************************************END OF FILE**********************/
