/*============================================================================
 * 硬件自检备用程序（不参与当前工程编译）
 * 作用：绕开定时器/PWM，用普通推挽输出依次单独点亮 R、G、B 各 1 秒，循环。
 *
 * 用法：若七色循环版仍只亮红灯，先备份当前 main.c，再把本文件内容替换进
 *       main.c（或把本文件改名为 main.c），重新编译下载后观察：
 *         - 红、绿、蓝三个灯能分别单独点亮 -> 灯珠和引脚硬件正常，问题在 PWM 配置；
 *         - 只有红灯亮，绿/蓝不亮         -> 硬件问题：查 D3 的 G/B 灯珠、R24(330R)/R44(100R) 焊接。
 *
 * 引脚：R=PB5, G=PB0, B=PB1（共阳，低电平点亮）。
 *==========================================================================*/
#include "stm32f10x.h"

#define TEST_PORT        GPIOB
#define TEST_R_PIN       GPIO_Pin_5
#define TEST_G_PIN       GPIO_Pin_0
#define TEST_B_PIN       GPIO_Pin_1
#define TEST_GPIO_CLK    RCC_APB2Periph_GPIOB

static volatile uint32_t g_delay_ms = 0;

static void Delay_ms(uint32_t ms)
{
    g_delay_ms = ms;
    while (g_delay_ms != 0) { }
}

static void Test_GPIO_Init(void)
{
    GPIO_InitTypeDef GPIO_InitStructure;

    RCC_APB2PeriphClockCmd(TEST_GPIO_CLK, ENABLE);

    GPIO_InitStructure.GPIO_Pin   = TEST_R_PIN | TEST_G_PIN | TEST_B_PIN;
    GPIO_InitStructure.GPIO_Mode  = GPIO_Mode_Out_PP;
    GPIO_InitStructure.GPIO_Speed = GPIO_Speed_50MHz;
    GPIO_Init(TEST_PORT, &GPIO_InitStructure);

    GPIO_SetBits(TEST_PORT, TEST_R_PIN | TEST_G_PIN | TEST_B_PIN); /* 全灭（高电平） */
}

static void SysTick_Init(void)
{
    SysTick_Config(SystemCoreClock / 1000);
}

int main(void)
{
    SysTick_Init();
    Test_GPIO_Init();

    while (1)
    {
        /* 红 */
        GPIO_ResetBits(TEST_PORT, TEST_R_PIN);
        Delay_ms(1000);
        GPIO_SetBits(TEST_PORT, TEST_R_PIN);

        /* 绿 */
        GPIO_ResetBits(TEST_PORT, TEST_G_PIN);
        Delay_ms(1000);
        GPIO_SetBits(TEST_PORT, TEST_G_PIN);

        /* 蓝 */
        GPIO_ResetBits(TEST_PORT, TEST_B_PIN);
        Delay_ms(1000);
        GPIO_SetBits(TEST_PORT, TEST_B_PIN);
    }
}

void TimingDelay_Decrement(void)
{
    if (g_delay_ms != 0)
    {
        g_delay_ms--;
    }
}
