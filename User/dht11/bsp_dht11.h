#ifndef __BSP_DHT11_H
#define __BSP_DHT11_H

#include "stm32f10x.h"

/*============================================================================
 * 文件   ：bsp_dht11.h
 * 功能   ：DHT11 温湿度传感器单总线驱动（STM32F10x 标准外设库）
 *
 * 硬件连接（以野火 F103 指南者开发板为例，插在板载「温湿度接口」）：
 *   DHT11 VCC  -> 3.3V
 *   DHT11 GND  -> GND
 *   DHT11 DATA -> PE6（模块自带 4.7k 上拉电阻）
 *
 * 移植方法：只需修改下面的 GPIO 宏（以及必要时的 TIM 宏）即可。
 *
 * 资源占用：
 *   · 1 个 GPIO：输入/输出动态切换，不使用外部中断
 *   · TIM4：1MHz 自由计数，仅驱动内部做微秒计时
 *
 * 使用步骤：
 *   1. DHT11_Init();
 *   2. 上电等待至少 2s 后，每隔 >= 2s 调用一次 DHT11_Read(&data);
 *      返回 DHT11_OK 表示接收且校验通过，data 有效；
 *      返回其它值表示本次读取失败，data 已被清零，应丢弃本次数据。
 *   3. 可用 DHT11_GetTemperature() / DHT11_GetHumidity() 直接取浮点值。
 *===========================================================================*/

/*------------------------------- 引脚配置 -------------------------------*/
#define DHT11_GPIO_CLK          RCC_APB2Periph_GPIOE
#define DHT11_GPIO_PORT         GPIOE
#define DHT11_GPIO_PIN          GPIO_Pin_6

/*------------------------------- 计时定时器 -------------------------------*/
/* 1MHz 自由计数，周期 0xFFFF；驱动独占，应用层不要再用 TIM4 */
#define DHT11_TIM               TIM4
#define DHT11_TIM_CLK           RCC_APB1Periph_TIM4

/*------------------------------- 返回值 -------------------------------*/
typedef enum
{
    DHT11_OK = 0,               /* 读取成功，校验通过 */
    DHT11_ERR_PARAM = 1,        /* 参数错误（data 为空指针） */
    DHT11_ERR_NO_RESPONSE = 2,  /* 传感器无应答：未接/未供电/引脚错 */
    DHT11_ERR_TIMEOUT = 3,      /* 应答后数据位传输超时（时序被打断） */
    DHT11_ERR_CHECKSUM = 4      /* 40bit 已收完但校验和不匹配，数据应丢弃 */
} DHT11_Status;

/*------------------------------- 数据结构 -------------------------------*/
typedef struct
{
    uint8_t humi_int;           /* 湿度整数部分（%RH） */
    uint8_t humi_deci;          /* 湿度小数部分（0~9，DHT11 实际通常为 0） */
    uint8_t temp_int;           /* 温度整数部分（℃ 的绝对值） */
    uint8_t temp_deci;          /* 温度小数部分（0~9，DHT11 实际通常为 0） */
    uint8_t temp_neg;           /* 1 = 负温度，0 = 正温度（温度低字节 bit7） */
    uint8_t check_sum;          /* 传感器发来的校验字节 */
} DHT11_Data;

void         DHT11_Init(void);
DHT11_Status DHT11_Read(DHT11_Data *data);
float        DHT11_GetTemperature(const DHT11_Data *data);
float        DHT11_GetHumidity(const DHT11_Data *data);

#endif /* __BSP_DHT11_H */
