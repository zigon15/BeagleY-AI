#pragma once

#include "ti_drivers_open_close.h"

#define CONSOLE_UART_BAUD 1000000U

/* SysConfig insists on 13x for this rate, which rounds to 923077 baud.
 * Override the generated parameters before opening: 48 MHz / 16 / 3. */
static inline void configureConsoleUart(void)
{
    UART_Params *params = &gUartParams[CONFIG_CONSOLE_UART];
    params->operMode = UART_OPER_MODE_16X;
    params->baudRate = CONSOLE_UART_BAUD;
    params->dataLength = UART_LEN_8;
    params->stopBits = UART_STOPBITS_1;
    params->parityType = UART_PARITY_NONE;
    params->hwFlowControl = false;
}
