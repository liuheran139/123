#include "stm32f10x.h"

/* 蜂鸣器引脚：PA8（原理图 BEEP，三极管驱动，高电平响） */
#define BEEP_GPIO_PORT        GPIOA
#define BEEP_GPIO_PIN         GPIO_Pin_8
#define BEEP_GPIO_CLK         RCC_APB2Periph_GPIOA

/* 软件延时计数（SysTick 已按 72MHz 配置为 1ms 中断一次） */
static volatile uint32_t g_delay_ms = 0;

/**
  * @brief  毫秒延时
  * @param  ms: 要延时的毫秒数
  */
static void Delay_ms(uint32_t ms)
{
    g_delay_ms = ms;
    while (g_delay_ms != 0)
    {
        /* 等待 SysTick_Handler 把计数减到 0 */
    }
}

/**
  * @brief  蜂鸣器初始化：PA8 推挽输出
  */
static void Beep_GPIO_Init(void)
{
    GPIO_InitTypeDef GPIO_InitStructure;

    RCC_APB2PeriphClockCmd(BEEP_GPIO_CLK, ENABLE);

    GPIO_InitStructure.GPIO_Pin   = BEEP_GPIO_PIN;
    GPIO_InitStructure.GPIO_Mode  = GPIO_Mode_Out_PP;   /* 推挽输出 */
    GPIO_InitStructure.GPIO_Speed = GPIO_Speed_50MHz;
    GPIO_Init(BEEP_GPIO_PORT, &GPIO_InitStructure);

    GPIO_ResetBits(BEEP_GPIO_PORT, BEEP_GPIO_PIN);      /* 初始关闭 */
}

/**
  * @brief  SysTick 初始化：1ms 中断一次（系统主频 72MHz）
  */
static void SysTick_Init(void)
{
    /* 滴答时钟取自内核时钟（72MHz），重装值 = 72000，即 1ms */
    SysTick_Config(SystemCoreClock / 1000);
}

/**
  * @brief  蜂鸣器响 n 声，每声响 200ms、间隔 200ms
  * @param  count: 响的次数
  */
static void Beep_N(int count)
{
    int i;
    for (i = 0; i < count; i++)
    {
        GPIO_SetBits(BEEP_GPIO_PORT, BEEP_GPIO_PIN);   /* 开响 */
        Delay_ms(200);
        GPIO_ResetBits(BEEP_GPIO_PORT, BEEP_GPIO_PIN); /* 停 */
        Delay_ms(200);
    }
}

int main(void)
{
    SysTick_Init();
    Beep_GPIO_Init();

    Beep_N(3);        /* 蜂鸣器响三声 */

    while (1)
    {
        /* 响完三声后保持静音 */
    }
}

/* 供 stm32f10x_it.c 的 SysTick_Handler 调用，每 1ms 减一次 */
void TimingDelay_Decrement(void)
{
    if (g_delay_ms != 0)
    {
        g_delay_ms--;
    }
}

/*********************************************END OF FILE**********************/
