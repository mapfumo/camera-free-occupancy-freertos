/**
 * @file telemetry.c
 * @brief See telemetry.h: USART1 for the occupancy line. The line itself
 *        is built in telemetry_format.c.
 */
#include "telemetry.h"

#include "stm32u5xx_hal.h"

static UART_HandleTypeDef uart1;

bool telemetry_uart_init(void) {
    __HAL_RCC_GPIOA_CLK_ENABLE();
    __HAL_RCC_USART1_CLK_ENABLE();

    GPIO_InitTypeDef gpio = {0};
    gpio.Pin = GPIO_PIN_9; /* PA9 = USART1_TX, AF7: the ST-LINK VCP's RX */
    gpio.Mode = GPIO_MODE_AF_PP;
    gpio.Pull = GPIO_NOPULL;
    gpio.Speed = GPIO_SPEED_FREQ_LOW;
    gpio.Alternate = GPIO_AF7_USART1;
    HAL_GPIO_Init(GPIOA, &gpio);

    uart1.Instance = USART1;
    uart1.Init.BaudRate = TELEMETRY_BAUD;
    uart1.Init.WordLength = UART_WORDLENGTH_8B;
    uart1.Init.StopBits = UART_STOPBITS_1;
    uart1.Init.Parity = UART_PARITY_NONE;
    uart1.Init.Mode = UART_MODE_TX;
    uart1.Init.HwFlowCtl = UART_HWCONTROL_NONE;
    uart1.Init.OverSampling = UART_OVERSAMPLING_16;
    uart1.Init.OneBitSampling = UART_ONE_BIT_SAMPLE_DISABLE;
    uart1.Init.ClockPrescaler = UART_PRESCALER_DIV1;
    uart1.AdvancedInit.AdvFeatureInit = UART_ADVFEATURE_NO_INIT;
    return HAL_UART_Init(&uart1) == HAL_OK;
}

bool telemetry_uart_write(const char *line, size_t len) {
    /* Polled, like fused_stream's blocking_write: ~11 ms for a ~130-byte
     * line. It runs in the lowest-priority task, so the CPU it spins goes
     * to nobody who needs it; the sensor tasks preempt it freely. */
    return HAL_UART_Transmit(&uart1, (const uint8_t *)line, (uint16_t)len, 100u) == HAL_OK;
}
