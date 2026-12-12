#pragma once

#include "ti_drivers_open_close.h"

#define HEADER_UART_BAUD 1000000U

/* SysConfig insists on 13x for this rate, which rounds to 923077 baud.
 * Override the generated parameters before opening: 48 MHz / 16 / 3. */
static inline void configureHeaderUart(void)
{
    UART_Params *params = &gUartParams[CONFIG_HEADER_UART];
    params->operMode = UART_OPER_MODE_16X;
    params->baudRate = HEADER_UART_BAUD;
    params->dataLength = UART_LEN_8;
    params->stopBits = UART_STOPBITS_1;
    params->parityType = UART_PARITY_NONE;
    params->hwFlowControl = false;
}
