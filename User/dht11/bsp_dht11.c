/*============================================================================
 * 文件   ：bsp_dht11.c
 * 功能   ：DHT11 温湿度传感器单总线驱动（STM32F10x 标准外设库）
 *
 * 单总线时序（依据奥松 DHT11 说明书 2022 版）：
 *   起始信号：主机拉低 SDA 18~30ms（本驱动 20ms），然后释放总线并切为输入上拉
 *   从机应答：DHT11 拉低 80us，再拉高 80us
 *   数据位  ：40bit，高位先发；每 bit 以 50~58us 低电平开始，
 *             随后高电平 23~27us 表示 0，高电平 68~74us 表示 1
 *             本驱动以 50us 为分界（高电平 > 50us 判为 1）
 *   数据格式：湿度整数 + 湿度小数 + 温度整数 + 温度小数 + 校验和
 *             温度低字节 bit7 为符号位：1 表示负温度
 *   校验    ：前 4 字节之和的低 8 位 == 第 5 字节
 *
 * GPIO 动态切换：
 *   发送起始信号前把 DATA 脚切成推挽输出并拉低；
 *   释放总线时拉高 30us 后立即切成上拉输入，此后 DATA 脚由 DHT11 驱动，
 *   主机只读 IDR（输入数据寄存器）；
 *   读取结束（无论成功失败）再切回推挽输出并拉高，保持总线空闲高电平。
 *
 * 计时方式：
 *   TIM4 预分频到 1MHz 自由计数，轮询边沿时读取 CNT 差值。
 *   不依赖空循环软件延时，编译优化级别变化也不影响时序。
 *===========================================================================*/

#include "bsp_dht11.h"

/*--------------------------- 时序参数 ---------------------------*/
#define DHT11_START_LOW_US      20000u  /* 起始信号拉低 20ms（18~30ms） */
#define DHT11_RELEASE_US        30u     /* 拉高释放 30us 后切输入（对应说明书 Tgo 10~35us） */
#define DHT11_WAIT_US           200u    /* 单个边沿等待超时（正常最长约 90us） */
#define DHT11_BIT1_TH_US        50u     /* 高电平 > 50us 判为 1，否则判为 0 */

/*--------------------------- GPIO 输入/输出动态切换 ---------------------------*/
/* 切为推挽输出：主机主动拉低（起始信号）/拉高（释放/空闲） */
static void DHT11_GPIO_Output(void)
{
    GPIO_InitTypeDef GPIO_InitStructure;

    GPIO_InitStructure.GPIO_Pin   = DHT11_GPIO_PIN;
    GPIO_InitStructure.GPIO_Mode  = GPIO_Mode_Out_PP;
    GPIO_InitStructure.GPIO_Speed = GPIO_Speed_50MHz;
    GPIO_Init(DHT11_GPIO_PORT, &GPIO_InitStructure);
}

/* 切为上拉输入：主机释放总线，由 DHT11 控制 DATA 电平，主机只读 */
static void DHT11_GPIO_Input(void)
{
    GPIO_InitTypeDef GPIO_InitStructure;

    GPIO_InitStructure.GPIO_Pin  = DHT11_GPIO_PIN;
    GPIO_InitStructure.GPIO_Mode = GPIO_Mode_IPU;
    GPIO_Init(DHT11_GPIO_PORT, &GPIO_InitStructure);
}

/* 读 DATA 脚当前电平 */
static uint8_t DHT11_ReadPin(void)
{
    return GPIO_ReadInputDataBit(DHT11_GPIO_PORT, DHT11_GPIO_PIN);
}

/*--------------------------- 微秒计时（TIM4 1MHz） ---------------------------*/
/* 忙等延时：最长 65535us，本驱动只用于 20000us 和 30us */
static void DHT11_DelayUs(uint16_t us)
{
    uint16_t start = (uint16_t)DHT11_TIM->CNT;

    while ((uint16_t)((uint16_t)DHT11_TIM->CNT - start) < us)
    {
    }
}

/* 等待引脚离开 level 电平：等到跳变返回 1，超过 timeout_us 仍不变返回 0 */
static uint8_t DHT11_WaitLeave(uint8_t level, uint16_t timeout_us)
{
    uint16_t start = (uint16_t)DHT11_TIM->CNT;

    while (DHT11_ReadPin() == level)
    {
        if ((uint16_t)((uint16_t)DHT11_TIM->CNT - start) > timeout_us)
        {
            return 0;
        }
    }

    return 1;
}

/*--------------------------- 初始化 ---------------------------*/
/**
  * @brief  初始化 DHT11 使用的 GPIO 与微秒计时定时器
  * @note   GPIO 初始为推挽输出高电平（总线空闲态）；
  *         TIM4 配置成 1MHz 自由计数，供驱动内部测脉宽。
  */
void DHT11_Init(void)
{
    TIM_TimeBaseInitTypeDef TIM_TimeBaseStructure;

    /* 1. GPIO：使能时钟，推挽输出并拉高，总线空闲为高电平 */
    RCC_APB2PeriphClockCmd(DHT11_GPIO_CLK, ENABLE);
    DHT11_GPIO_Output();
    GPIO_SetBits(DHT11_GPIO_PORT, DHT11_GPIO_PIN);

    /* 2. TIM4：SystemCoreClock/1000000 分频 -> 1MHz，1 个计数 = 1us */
    RCC_APB1PeriphClockCmd(DHT11_TIM_CLK, ENABLE);

    TIM_TimeBaseStructInit(&TIM_TimeBaseStructure);
    TIM_TimeBaseStructure.TIM_Period        = 0xFFFF;
    TIM_TimeBaseStructure.TIM_Prescaler     = (uint16_t)(SystemCoreClock / 1000000u - 1u);
    TIM_TimeBaseStructure.TIM_ClockDivision = TIM_CKD_DIV1;
    TIM_TimeBaseStructure.TIM_CounterMode   = TIM_CounterMode_Up;
    TIM_TimeBaseInit(DHT11_TIM, &TIM_TimeBaseStructure);
    TIM_Cmd(DHT11_TIM, ENABLE);
}

/*--------------------------- 读一个字节（MSB 先行） ---------------------------*/
/**
  * @brief  从 DHT11 读 8 位数据
  * @param  status：出错时写入 DHT11_ERR_TIMEOUT
  * @retval 读到的字节（status 为错误时返回 0）
  * @note   调用时总线已处于“每个 bit 的起始低电平”阶段：
  *           等低电平结束（上升沿）→ 记录 t0 → 等高电平结束（下降沿）→ 记录 t1
  *           t1 - t0 > 50us 为 1，否则为 0
  */
static uint8_t DHT11_ReadByte(DHT11_Status *status)
{
    uint8_t  i;
    uint8_t  byte = 0;
    uint16_t t0, t1;

    for (i = 0; i < 8; i++)
    {
        /* 等本 bit 的 50us 低电平结束 */
        if (!DHT11_WaitLeave(0, DHT11_WAIT_US))
        {
            *status = DHT11_ERR_TIMEOUT;
            return 0;
        }

        t0 = (uint16_t)DHT11_TIM->CNT;

        /* 等高电平结束，脉宽即数据：~27us 为 0，~70us 为 1 */
        if (!DHT11_WaitLeave(1, DHT11_WAIT_US))
        {
            *status = DHT11_ERR_TIMEOUT;
            return 0;
        }

        t1 = (uint16_t)DHT11_TIM->CNT;

        byte <<= 1;                                         /* 高位先发 */
        if ((uint16_t)(t1 - t0) > DHT11_BIT1_TH_US)
        {
            byte |= 0x01;
        }
    }

    return byte;
}

/*--------------------------- 读取温湿度 ---------------------------*/
/**
  * @brief  完成一次 DHT11 通信：起始信号 → 等待应答 → 读 40bit → 校验 → 解析
  * @param  data：输出，校验通过后填入温湿度；失败时清零
  * @retval DHT11_OK              成功
  *         DHT11_ERR_PARAM        data 为空指针
  *         DHT11_ERR_NO_RESPONSE  传感器无应答
  *         DHT11_ERR_TIMEOUT      应答或数据位读取超时
  *         DHT11_ERR_CHECKSUM     校验和不匹配
  * @note   两次调用间隔必须 >= 2s；上电后等待 >= 2s 再首次调用。
  */
DHT11_Status DHT11_Read(DHT11_Data *data)
{
    uint8_t      raw[5];
    uint8_t      i;
    uint8_t      sum;
    DHT11_Status status = DHT11_OK;

    if (data == 0)
    {
        return DHT11_ERR_PARAM;
    }

    /* 先清零，避免读取失败时调用者误用上一次的旧数据 */
    data->humi_int  = 0;
    data->humi_deci = 0;
    data->temp_int  = 0;
    data->temp_deci = 0;
    data->temp_neg  = 0;
    data->check_sum = 0;

    /* 1. 起始信号：切输出，拉低总线 20ms */
    DHT11_GPIO_Output();
    GPIO_ResetBits(DHT11_GPIO_PORT, DHT11_GPIO_PIN);
    DHT11_DelayUs((uint16_t)DHT11_START_LOW_US);

    /* 2. 释放总线：拉高 30us 后切输入上拉，把总线交给 DHT11 */
    GPIO_SetBits(DHT11_GPIO_PORT, DHT11_GPIO_PIN);
    DHT11_DelayUs((uint16_t)DHT11_RELEASE_US);
    DHT11_GPIO_Input();

    /* 3. 等待应答：DHT11 会在 20~40us 内主动拉低总线（应答低 80us + 高 80us） */
    if (!DHT11_WaitLeave(1, DHT11_WAIT_US))
    {
        /* 一直是高电平：没有低电平到来，说明传感器没响应 */
        DHT11_GPIO_Output();
        GPIO_SetBits(DHT11_GPIO_PORT, DHT11_GPIO_PIN);
        return DHT11_ERR_NO_RESPONSE;
    }

    /* 等应答低电平结束（80us），再等应答高电平结束（80us） */
    if (!DHT11_WaitLeave(0, DHT11_WAIT_US) || !DHT11_WaitLeave(1, DHT11_WAIT_US))
    {
        status = DHT11_ERR_TIMEOUT;
        goto dht11_exit;
    }

    /* 4. 逐位读取 5 字节（40bit）：湿度整数、湿度小数、温度整数、温度小数、校验和 */
    for (i = 0; i < 5; i++)
    {
        raw[i] = DHT11_ReadByte(&status);
        if (status != DHT11_OK)
        {
            goto dht11_exit;
        }
    }

    /* 5. 最后一 bit 之后 DHT11 还会拉低约 50us 再释放，等它把总线放开 */
    (void)DHT11_WaitLeave(0, DHT11_WAIT_US);

dht11_exit:
    /* 无论成功失败，都把总线恢复成主机推挽输出高电平的空闲状态 */
    DHT11_GPIO_Output();
    GPIO_SetBits(DHT11_GPIO_PORT, DHT11_GPIO_PIN);

    if (status != DHT11_OK)
    {
        return status;
    }

    /* 6. 校验：前 4 字节之和（按 uint8_t 自然溢出）应等于第 5 字节 */
    sum = (uint8_t)(raw[0] + raw[1] + raw[2] + raw[3]);
    if (sum != raw[4])
    {
        return DHT11_ERR_CHECKSUM;
    }

    /* 7. 解析并输出 */
    data->humi_int  = raw[0];
    data->humi_deci = (uint8_t)(raw[1] & 0x0Fu);
    data->temp_int  = raw[2];
    data->temp_deci = (uint8_t)(raw[3] & 0x0Fu);
    data->temp_neg  = (raw[3] & 0x80u) ? 1u : 0u;   /* 温度低字节 bit7：1 表示负温 */
    data->check_sum = raw[4];

    return DHT11_OK;
}

/*--------------------------- 数值换算辅助 ---------------------------*/
/**
  * @brief  把数据结构换算成带符号的温度值（℃）
  */
float DHT11_GetTemperature(const DHT11_Data *data)
{
    float t;

    if (data == 0)
    {
        return 0.0f;
    }

    t = (float)data->temp_int + (float)data->temp_deci * 0.1f;
    return data->temp_neg ? -t : t;
}

/**
  * @brief  把数据结构换算成湿度值（%RH）
  */
float DHT11_GetHumidity(const DHT11_Data *data)
{
    if (data == 0)
    {
        return 0.0f;
    }

    return (float)data->humi_int + (float)data->humi_deci * 0.1f;
}

/*********************************************END OF FILE**********************/
