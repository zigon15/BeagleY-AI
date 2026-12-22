#include "console.h"
#include "ti_drivers_open_close.h"
#include <kernel/dpl/ClockP.h>
#include <kernel/dpl/HwiP.h>
#include <kernel/dpl/SemaphoreP.h>

/* DebugP serializes producers. IRQ exclusion protects the shared FIFO and
 * interrupt-enable register. Unsigned distance keeps all 1024 slots usable. */
static volatile uint8_t ring[1024];
static volatile uint32_t head, tail;
static uint32_t blockedUs;
static SemaphoreP_Object space;
static bool initialized;
static volatile bool waiting;

void consoleInit(void)
{
    initialized = SemaphoreP_constructBinary(&space, 0) == SystemP_SUCCESS;
}

static uint32_t fifoLevel(uint32_t base)
{
    return HW_RD_REG32(base + UART_TXFIFO_LVL) & UART_TXFIFO_LVL_TXFIFO_LVL_MASK;
}

/* Called by TI's UART ISR at the 32-byte threshold, or with IRQs masked. */
void consoleTxRefill(uint32_t base)
{
    uint32_t level = fifoLevel(base);
    while (tail != head && level < UART_FIFO_SIZE) {
        UART_putChar(base, ring[tail % sizeof(ring)]);
        ++tail;
        ++level;
    }
    if (tail == head)
        UART_intrDisable(base, UART_INTR_THR);
    if (waiting && head - tail < sizeof(ring)) {
        waiting = false;
        SemaphoreP_post(&space);
    }
}

void consolePutChar(char ch)
{
    UART_Config *uart = gUartHandle[CONFIG_CONSOLE_UART];
    if (!uart)
        return;
    uint32_t base = uart->attrs->baseAddr;
    uintptr_t key = HwiP_disable();
    if (head - tail == sizeof(ring)) {
        uint32_t start = ClockP_getTimeUsec();
        do {
            /* Arm before unmasking so an immediate TX IRQ cannot be lost.
             * Only the already-serialized writer can be waiting here. */
            waiting = initialized && !(key & 0x80U) && !HwiP_inISR();
            bool pend = waiting;
            HwiP_restore(key);
            if (pend)
                SemaphoreP_pend(&space, ClockP_usecToTicks(10000));
            key = HwiP_disable();
            waiting = false;
            /* Bounded wait and polling fallback for masked/error paths. */
            if (head - tail == sizeof(ring))
                consoleTxRefill(base);
        } while (head - tail == sizeof(ring));
        blockedUs += (uint32_t)ClockP_getTimeUsec() - start;
    }
    bool empty = head == tail;
    if (empty && fifoLevel(base) < UART_FIFO_SIZE) {
        UART_putChar(base, (uint8_t)ch);
    } else {
        ring[head % sizeof(ring)] = (uint8_t)ch;
        ++head;
        if (empty)
            UART_intrEnable(base, UART_INTR_THR);
    }
    HwiP_restore(key);
}

uint32_t consoleBlockedUs(void)
{
    return blockedUs;
}

void consoleFlush(void)
{
    UART_Config *uart = gUartHandle[CONFIG_CONSOLE_UART];
    if (!uart)
        return;
    /* Drain software before waiting for the FIFO and last stop bit. */
    while (tail != head) {
        uintptr_t key = HwiP_disable();
        consoleTxRefill(uart->attrs->baseAddr);
        HwiP_restore(key);
    }
    UART_flushTxFifo(uart);
}
