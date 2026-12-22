#include "uart-rx.h"
#ifndef HOST_UART
#include <drivers/uart.h>
#include "FreeRTOS.h"
#include "semphr.h"
static StaticSemaphore_t signalStorage;
static SemaphoreHandle_t signalRx;
#else
#define taskENTER_CRITICAL() ((void)0)
#define taskEXIT_CRITICAL() ((void)0)
#endif

/* One producer (UART ISR), one consumer. On loss, invalidate the queued
 * prefix so a truncated command cannot be submitted as a valid line. */
static struct {
    uint8_t bytes[256];
    uint8_t head, tail;
    unsigned fault;
} uartRx;

void consoleReceive(uint8_t ch, unsigned fault)
{
    uint8_t next = uartRx.head + 1;
    if (next == uartRx.tail) fault |= RX_OVERFLOW;
    if (fault) {
        uartRx.fault |= fault;
        uartRx.tail = uartRx.head;
        return;
    }
    uartRx.bytes[uartRx.head] = ch;
    uartRx.head = next;
}

#ifndef HOST_UART
void consoleStart(uint32_t base)
{
    signalRx = xSemaphoreCreateBinaryStatic(&signalStorage);
    configASSERT(signalRx);
    UART_intrEnable(base, UART_INTR_RHR_CTI | UART_INTR_LINE_STAT);
}

/* Called by the SDK's shared RX/TX ISR, including on character timeout. */
uint32_t consoleFifo(uint32_t base)
{
    uint32_t count = 0;
    for (;;) {
        uint32_t status = UART_readLineStatus(base);
        unsigned fault = status & UART_OVERRUN_ERROR ? RX_OVERRUN : 0;
        if (status & (UART_PARITY_ERROR | UART_FRAMING_ERROR | UART_BREAK_DETECTED_ERROR))
            fault |= RX_LINE_ERROR;
        if (status & UART_LSR_RX_FIFO_E_MASK) {
            consoleReceive(HW_RD_REG32(base + UART_RHR), fault);
            ++count;
        } else {
            if (fault) consoleReceive(0, fault);
            break;
        }
    }
    if (count || uartRx.fault) {
        BaseType_t wake = pdFALSE;
        xSemaphoreGiveFromISR(signalRx, &wake);
        portYIELD_FROM_ISR(wake);
    }
    return count;
}

/* Before the CLI starts, the Boot Manager consumes individual menu keys. */
int consoleKey(unsigned ms)
{
    for (;;) {
        taskENTER_CRITICAL();
        int key = -1;
        if (uartRx.fault) {
            uartRx.tail = uartRx.head;
            uartRx.fault = 0;
            key = 0;
        } else if (uartRx.head != uartRx.tail) {
            key = uartRx.bytes[uartRx.tail++];
        }
        taskEXIT_CRITICAL();
        if (key >= 0) return key;
        if (!xSemaphoreTake(signalRx, ms ? pdMS_TO_TICKS(ms) : portMAX_DELAY)) return -1;
    }
}
#endif

void consoleDrain(void)
{
#ifndef HOST_UART
    xSemaphoreTake(signalRx, portMAX_DELAY);
#endif
    for (;;) {
        taskENTER_CRITICAL();
        unsigned fault = uartRx.fault;
        uartRx.fault = 0;
        uint8_t tail = uartRx.tail;
        int ch = -1;
        if (tail != uartRx.head) {
            ch = uartRx.bytes[tail];
            uartRx.bytes[tail] = 0;
            ++uartRx.tail;
        }
        taskEXIT_CRITICAL();
        if (fault) consoleFault(fault);
        if (ch < 0) break;
        consoleInput(ch);
    }
}
