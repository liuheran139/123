/*============================================================================
 * 工程   ：iSO-STM32（野火「指南者」STM32F103VET6 开发板）
 * 文件   ：main.c
 * 功能   ：按键控制
 *           · K1（PA0）按一下 → 蜂鸣器自动播一遍 SOS（…———…），播完自己停
 *           · K2（PC13）按一下 → 七色灯亮；再按一下 → 全灭
 *           七色循环：红 → 橙 → 黄 → 绿 → 青 → 蓝 → 紫，每色 1 秒，硬切换无渐变。
 *
 * SOS 的莫尔斯节拍（单位 = 150ms）：
 *   点  ·  = 1 单位         划  —  = 3 单位
 *   同字母内间隔 = 1 单位    字母之间间隔 = 3 单位
 *   S = · · ·     O = — — —     S = · · ·
 *   播完再空 4 个单位，整个过程约 4.6 秒。
 *
 * 灯：软件 PWM（32 级，一帧约 1.3ms ≈ 760Hz），PB5/PB0/PB1 普通推挽输出，
 *     不用 TIM3、不用重映射、不用中断。
 * 蜂鸣器：PA8，NPN 三极管驱动，高电平导通；2.5kHz 方波，有源/无源都能响。
 *     方波是嵌在灯的 PWM 帧里翻转的，所以叫的时候灯不闪、不变暗。
 * 按键：上电时自动记下 PA0 / PC13 的空闲电平，之后只要"电平变了"就算按下，
 *     所以这块板按键是按下为高还是为低都能识别（上电时别按着键）。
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

/* 一帧约 1.3ms，750 帧 ≈ 1 秒换一色 */
#define FRAMES_PER_COLOR    750
#define FRAMES_OF_1MS       3       /* 1ms ≈ 3/4 帧，下面按 ms*3/4 折算 */

/* 每 8 帧（≈10ms）扫一次按键 */
#define KEY_SCAN_FRAMES     8

/* 连续几次采样一致才认账（2 次 ≈ 20ms 消抖） */
#define KEY_STABLE_CNT      2

/*--------------------------- 三、蜂鸣器 ---------------------------*/
#define BEEP_PORT           GPIOA
#define BEEP_GPIO_CLK       RCC_APB2Periph_GPIOA
#define BEEP_PIN            GPIO_Pin_8      /* NPN 驱动：高电平响，低电平停 */

/* 方波频率：每几个 PWM 步翻转一次。40us * 5 = 200us -> 2.5kHz */
#define BEEP_HALF_STEPS     5

/*--------------------------- 四、按键 ---------------------------*/
#define KEY1_PORT           GPIOA
#define KEY1_PIN            GPIO_Pin_0      /* K1：播 SOS */
#define KEY2_PORT           GPIOC
#define KEY2_PIN            GPIO_Pin_13     /* K2：七色灯开关 */

#define KEY1_MASK           0x01
#define KEY2_MASK           0x02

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
static uint8_t  g_light_on   = 0;       /* K2 控制：0 灭，1 七色循环 */
static uint8_t  g_color_idx  = 0;       /* 当前颜色号 */
static uint8_t  g_cur_r      = 0;       /* 当前色的 PWM 级数（0~PWM_STEPS） */
static uint8_t  g_cur_g      = 0;
static uint8_t  g_cur_b      = 0;

static uint16_t g_frame_cnt  = 0;       /* 换色计时 */
static uint16_t g_key_div    = 0;       /* 按键扫描分频 */

static uint8_t  g_beep_on    = 0;       /* 1 = 蜂鸣器正在发声 */
static uint8_t  g_beep_div   = 0;
static uint8_t  g_beep_level = 0;

static uint8_t  g_sos_run    = 0;       /* 1 = SOS 正在播 */
static uint8_t  g_sos_idx    = 0;       /* 当前播到第几步 */
static uint16_t g_sos_left   = 0;       /* 当前这一步还剩几帧 */

static uint8_t  g_idle_k1    = 0;       /* 上电时 PA0 的空闲电平 */
static uint8_t  g_idle_k2    = 0;       /* 上电时 PC13 的空闲电平 */
static uint8_t  g_key_now    = 0;       /* 消抖后的按键状态 */

/*--------------------------- 八、空转延时（不用中断） ---------------------------*/
/* 72MHz 下，内层 9 次空操作约 1us（-O0 粗略标定，差一点不影响亮度） */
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

/*--------------------------- 九、蜂鸣器 ---------------------------*/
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

/*--------------------------- 十、SOS 播放 ---------------------------*/
/* 毫秒 -> 帧数：一帧约 1.3ms */
static uint16_t FramesOfMs(uint16_t ms)
{
    uint16_t f = (uint16_t)((uint32_t)ms * FRAMES_OF_1MS / 4u);
    return (f == 0) ? 1 : f;
}

/* K1 按下时调用：从第一步重新开始播 */
static void Sos_Start(void)
{
    g_sos_idx  = 0;
    g_sos_run  = 1;
    g_sos_left = FramesOfMs(SosTable[0].ms);
    g_beep_on  = SosTable[0].on;
}

/* 主循环每帧调用一次：倒计时到点就切下一步，走完自动停 */
static void Sos_Service(void)
{
    if (!g_sos_run)
    {
        return;
    }

    if (g_sos_left != 0)
    {
        g_sos_left--;
    }

    if (g_sos_left != 0)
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
        g_sos_left = FramesOfMs(SosTable[g_sos_idx].ms);
        g_beep_on  = SosTable[g_sos_idx].on;
    }
}

/*--------------------------- 十一、RGB 引脚与亮度 ---------------------------*/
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

/*--------------------------- 十二、按键 ---------------------------*/
static void Key_Init(void)
{
    GPIO_InitTypeDef GPIO_InitStructure;

    /* PA0、PC13 都是输入，板上有 4.7K 下拉/上拉 + 104 电容，这里用浮空输入 */
    RCC_APB2PeriphClockCmd(RCC_APB2Periph_GPIOA | RCC_APB2Periph_GPIOC, ENABLE);

    GPIO_InitStructure.GPIO_Pin   = KEY1_PIN;
    GPIO_InitStructure.GPIO_Mode  = GPIO_Mode_IN_FLOATING;
    GPIO_InitStructure.GPIO_Speed = GPIO_Speed_50MHz;
    GPIO_Init(KEY1_PORT, &GPIO_InitStructure);

    GPIO_InitStructure.GPIO_Pin   = KEY2_PIN;
    GPIO_Init(KEY2_PORT, &GPIO_InitStructure);

    /* 记下空闲电平：以后"电平跟它不一样"就是按下，按下为高/为低都能识别 */
    Delay_us(1000);
    g_idle_k1 = GPIO_ReadInputDataBit(KEY1_PORT, KEY1_PIN) ? 1 : 0;
    g_idle_k2 = GPIO_ReadInputDataBit(KEY2_PORT, KEY2_PIN) ? 1 : 0;
}

/* 读原始按键状态：bit0 = K1 按下，bit1 = K2 按下 */
static uint8_t Key_ReadRaw(void)
{
    uint8_t s = 0;

    if ((GPIO_ReadInputDataBit(KEY1_PORT, KEY1_PIN) ? 1 : 0) != g_idle_k1)
    {
        s |= KEY1_MASK;
    }

    if ((GPIO_ReadInputDataBit(KEY2_PORT, KEY2_PIN) ? 1 : 0) != g_idle_k2)
    {
        s |= KEY2_MASK;
    }

    return s;
}

/* 每 ~10ms 调用一次：消抖 + 处理按键"按下"的那一下 */
static void Key_Scan(void)
{
    static uint8_t cand = 0;
    static uint8_t cnt  = 0;

    uint8_t raw = Key_ReadRaw();

    if (raw != cand)                /* 状态变了，重新计时 */
    {
        cand = raw;
        cnt  = 0;
        return;
    }

    if (cnt < KEY_STABLE_CNT)       /* 再等几次，确认稳定 */
    {
        cnt++;
        return;
    }

    if (raw != g_key_now)
    {
        uint8_t press = (uint8_t)(raw & ~g_key_now);    /* 新按下的键 */

        if (press & KEY1_MASK)
        {
            Sos_Start();                                /* K1：播一遍 SOS */
        }

        if (press & KEY2_MASK)
        {
            g_light_on  = (uint8_t)(g_light_on ? 0 : 1);
            g_color_idx = 0;
            g_frame_cnt = 0;
            RGB_LoadColor(0);
        }

        g_key_now = raw;
    }
}

/*--------------------------- 十三、主函数 ---------------------------*/
int main(void)
{
    Beep_Init();            /* PA8 低电平，上电不响 */
    RGB_Init();             /* 三脚推挽输出，先全灭 */
    Key_Init();             /* PA0 / PC13 输入，记下空闲电平 */

    while (1)
    {
        /* 一帧 PWM：K2 开着就输出当前色，关着就输出全黑（保证节奏和蜂鸣器不断） */
        if (g_light_on)
        {
            RGB_Frame(g_cur_r, g_cur_g, g_cur_b);
        }
        else
        {
            RGB_Frame(0, 0, 0);
        }

        /* SOS 节拍推进 */
        Sos_Service();

        /* 换色计时：750 帧 ≈ 1 秒 */
        if (++g_frame_cnt >= FRAMES_PER_COLOR)
        {
            g_frame_cnt = 0;

            if (g_light_on)
            {
                g_color_idx = (uint8_t)((g_color_idx + 1) % COLOR_COUNT);
                RGB_LoadColor(g_color_idx);
            }
        }

        /* 每 8 帧（≈10ms）扫一次按键 */
        if (++g_key_div >= KEY_SCAN_FRAMES)
        {
            g_key_div = 0;
            Key_Scan();
        }
    }
}

/*--------------------------- 十四、兼容 stm32f10x_it.c ---------------------------*/
/* stm32f10x_it.c 的 SysTick_Handler 会调用它。本程序没有开 SysTick，
 * 留着只是为了工程能正常链接。 */
void TimingDelay_Decrement(void)
{
}

/*********************************************END OF FILE**********************/
