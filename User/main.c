/*============================================================================
 * 工程   ：iSO-STM32（野火「指南者」STM32F103VET6 开发板）
 * 文件   ：main.c
 * 功能   ：一颗共阳 RGB 全色灯做"彩虹灯"——七色循环，换色平滑渐变。
 *
 * ■■ 上一版"只亮红灯 / 一个都不亮"的根因（已修好）■■
 *   原工程 iSO-STM32.uvprojx 的 USER 组里只有 main.c，**没有把 stm32f10x_it.c
 *   加进工程**。于是 startup_stm32f10x_hd.s 里那个"弱定义"的默认中断处理函数
 *   被链接进来，SysTick 一进中断就死在默认处理函数（死循环 B .）：
 *     · 上一版：先把红灯点亮，再 Delay_ms 等 SysTick —— 一进中断就卡死，
 *               所以灯永远停在"红"；
 *     · 这一版：第一帧是"全灭"，同样卡死在中断 —— 所以一个都不亮。
 *   解决：① 已把 stm32f10x_it.c 加进工程（中断函数真正生效）；
 *         ② 本文件改成完全不依赖中断的纯空转延时，双保险。
 *
 * 硬件接线（对应原理图 LED 页）：
 *   D3 公共阳极 —— 3V3
 *   D3 R 阴极   —— R20(470Ω) —— PB5
 *   D3 G 阴极   —— R24(330Ω) —— PB0
 *   D3 B 阴极   —— R44(100Ω) —— PB1
 *   共阳极：引脚输出低电平灯亮，输出高电平灯灭。
 *
 * 亮度：软件 PWM（32 级，一帧约 1.3ms ≈ 760Hz），三个脚就是普通推挽输出，
 *       不用 TIM3、不用重映射、不用中断。
 *
 * 上电自检（默认开启）：
 *   全灭 0.5s → 红闪 3 次(亮0.5s/灭0.5s) → 绿 1.5s → 蓝 1.5s → 红 1.5s
 *   → 全灭 0.3s → 进入七色循环。
 *===========================================================================*/

#include "stm32f10x.h"

/*--------------------------- 一、引脚 ---------------------------*/
#define RGB_PORT            GPIOB
#define RGB_GPIO_CLK        RCC_APB2Periph_GPIOB

#define RGB_R_PIN           GPIO_Pin_5      /* 红 */
#define RGB_G_PIN           GPIO_Pin_0      /* 绿 */
#define RGB_B_PIN           GPIO_Pin_1      /* 蓝 */
#define RGB_ALL_PIN         (RGB_R_PIN | RGB_G_PIN | RGB_B_PIN)

/*--------------------------- 二、软件 PWM 参数 ---------------------------*/
#define PWM_STEPS           32      /* 亮度级数 */
#define PWM_STEP_US         40      /* 每级时长(us)，32*40 ≈ 1.3ms 一帧 */

/* 每色停留、换色渐变时间、渐变步长（ms） */
#define HOLD_MS             600
#define FADE_MS             250
#define FADE_STEP_MS        10

/* 1 = 上电先跑自检；调通后可改 0 直接进彩虹 */
#define BOOT_SELF_TEST      1

/* 1 = 换色平滑渐变；0 = 七色硬切换 */
#define USE_FADE            1

/*--------------------------- 三、蜂鸣器 ---------------------------*/
#define BEEP_PORT           GPIOA
#define BEEP_PIN            GPIO_Pin_8      /* NPN 驱动，高电平响 */

/*--------------------------- 四、七色表 ---------------------------*/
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

/*--------------------------- 五、空转延时（不用中断） ---------------------------*/
/* 72MHz 下，内层 9 次空操作约 1us（-O0 粗略标定，频率差一点不影响亮度） */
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

static void Delay_ms(uint32_t ms)
{
    while (ms--)
    {
        Delay_us(1000);
    }
}

/*--------------------------- 六、蜂鸣器关闭 ---------------------------*/
static void Beep_Init(void)
{
    GPIO_InitTypeDef GPIO_InitStructure;

    RCC_APB2PeriphClockCmd(RCC_APB2Periph_GPIOA, ENABLE);

    GPIO_InitStructure.GPIO_Pin   = BEEP_PIN;
    GPIO_InitStructure.GPIO_Mode  = GPIO_Mode_Out_PP;
    GPIO_InitStructure.GPIO_Speed = GPIO_Speed_50MHz;
    GPIO_Init(BEEP_PORT, &GPIO_InitStructure);

    GPIO_ResetBits(BEEP_PORT, BEEP_PIN);        /* 上电不响 */
}

/*--------------------------- 七、RGB 引脚初始化 ---------------------------*/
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

/*--------------------------- 八、直接全灭一段时间 ---------------------------*/
static void RGB_Off(uint16_t ms)
{
    GPIO_SetBits(RGB_PORT, RGB_ALL_PIN);    /* 三脚全高 -> 共阳全灭 */
    Delay_ms(ms);
}

/*--------------------------- 九、一帧软件 PWM ---------------------------*/
/**
  * @brief  输出一帧 PWM，r/g/b 为"亮多少级"（0~PWM_STEPS）
  * @note   共阳极：输出低电平 = 点亮
  */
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

/*--------------------------- 九、按亮度显示一段时间 ---------------------------*/
/**
  * @brief  用给定亮度（0~255）持续显示 ms 毫秒
  * @note   一帧约 1.3ms，所以 ms 换算成帧数按 3/4 折算
  */
static void RGB_Show(uint8_t r, uint8_t g, uint8_t b, uint16_t ms)
{
    uint8_t rr = (uint8_t)((uint16_t)r * PWM_STEPS / 255u);
    uint8_t gg = (uint8_t)((uint16_t)g * PWM_STEPS / 255u);
    uint8_t bb = (uint8_t)((uint16_t)b * PWM_STEPS / 255u);

    uint16_t frames = (uint16_t)((uint32_t)ms * 3u / 4u);
    uint16_t f;

    if (frames == 0)
    {
        frames = 1;
    }

    for (f = 0; f < frames; f++)
    {
        RGB_Frame(rr, gg, bb);
    }
}

/*--------------------------- 十、换色渐变 ---------------------------*/
#if USE_FADE
static void RGB_Fade(uint8_t from, uint8_t to)
{
    int16_t r0 = ColorTable[from][0];
    int16_t g0 = ColorTable[from][1];
    int16_t b0 = ColorTable[from][2];
    int16_t r1 = ColorTable[to][0];
    int16_t g1 = ColorTable[to][1];
    int16_t b1 = ColorTable[to][2];

    uint8_t steps = FADE_MS / FADE_STEP_MS;
    uint8_t i;

    for (i = 1; i <= steps; i++)
    {
        RGB_Show((uint8_t)(r0 + (r1 - r0) * i / steps),
                 (uint8_t)(g0 + (g1 - g0) * i / steps),
                 (uint8_t)(b0 + (b1 - b0) * i / steps),
                 FADE_STEP_MS);
    }
}
#endif

/*--------------------------- 十一、上电自检 ---------------------------*/
#if BOOT_SELF_TEST
static void RGB_SelfTest(void)
{
    uint8_t k;

    RGB_Off(500);                           /* 先全灭 */

    for (k = 0; k < 3; k++)                 /* 红闪 3 次：确认程序真的在跑 */
    {
        RGB_Show(255, 0, 0, 500);
        RGB_Off(500);
    }

    RGB_Show(0, 255, 0, 1500);              /* 只亮绿 */
    RGB_Show(0, 0, 255, 1500);              /* 只亮蓝 */
    RGB_Show(255, 0, 0, 1500);              /* 只亮红 */
    RGB_Off(300);
}
#endif

/*--------------------------- 十二、主函数 ---------------------------*/
int main(void)
{
    uint8_t i;

    Beep_Init();            /* 蜂鸣器关掉 */
    RGB_Init();             /* 三脚推挽输出，先全灭 */

#if BOOT_SELF_TEST
    RGB_SelfTest();
#endif

    while (1)
    {
        for (i = 0; i < COLOR_COUNT; i++)
        {
            RGB_Show(ColorTable[i][0], ColorTable[i][1], ColorTable[i][2], HOLD_MS);

#if USE_FADE
            RGB_Fade(i, (uint8_t)((i + 1) % COLOR_COUNT));
#endif
        }
    }
}

/*--------------------------- 十三、兼容 stm32f10x_it.c ---------------------------*/
/* stm32f10x_it.c 的 SysTick_Handler 会调用它。本程序没有开 SysTick，
 * 留着只是为了工程能正常链接；以后要用 1ms 中断延时，直接在这里加计数即可。 */
void TimingDelay_Decrement(void)
{
}

/*********************************************END OF FILE**********************/
