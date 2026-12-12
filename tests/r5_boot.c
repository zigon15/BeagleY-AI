/* Simulate the two R5s' UART FIFO, IRQ threshold and transmitted byte stream.
 * Use the target's actual formatter, circular buffer and timing report. */
#include <assert.h>
#include <stdarg.h>
#include <string.h>
#include "ti_drivers_open_close.h"
#include "gtc_time.h"
#include "mailbox.h"
#include "console.h"

static UART_Attrs attrs = {.baseAddr = 0x1000};
static UART_Config uart = {.attrs = &attrs};
UART_Handle gUartHandle[1] = {&uart};
static struct boot_timing boot;
static struct mailbox shared;
static unsigned mask, ier, level, elapsed, signal, irqs;
static bool immediate, polling;
static char fifo[64], wire[65536];
static size_t sent;

static void drain(unsigned n)
{
    assert(n <= level && sent + n < sizeof(wire));
    memcpy(wire + sent, fifo, n);
    sent += n;
    level -= n;
    memmove(fifo, fifo + n, level);
    elapsed += n * 87;
    if (!mask && level <= 32 && (ier & UART_INTR_THR)) {
        ++irqs;
        mask = 0x80;
        consoleTxRefill(attrs.baseAddr);
        mask = 0;
    }
}

static unsigned readLevel(unsigned addr)
{
    assert(addr == attrs.baseAddr + UART_TXFIFO_LVL && mask);
    if (polling && level)
        drain(1);
    return level;
}

static void enqueue(uint8_t ch)
{
    assert(mask && level < sizeof(fifo));
    fifo[level++] = ch;
}

#undef HW_RD_REG32
#define HW_RD_REG32(addr) readLevel(addr)
#define UART_putChar(base, ch) enqueue(ch)
#define UART_intrEnable(base, flags) (ier |= (flags))
#define UART_intrDisable(base, flags) (ier &= ~(flags))
#include "console.c"
#undef MAILBOX
#undef BOOT_TIMING
#define MAILBOX (&shared)
#define BOOT_TIMING (&boot)
#include "boot_profile.c"

uintptr_t HwiP_disable(void) { unsigned old = mask; mask = 0x80; return old; }
void HwiP_restore(uintptr_t old)
{
    mask = old;
    if (!mask && immediate && waiting)
        drain(32); /* ISR runs between enabling IRQs and pending. */
}
uint32_t HwiP_inISR(void) { return 0; }
uint64_t ClockP_getTimeUsec(void) { return elapsed; }
uint64_t ClockP_usecToTicks(uint64_t us) { return us / 1000; }
int32_t SemaphoreP_constructBinary(SemaphoreP_Object *s, uint32_t value)
{
    signal = value;
    return SystemP_SUCCESS;
}
void SemaphoreP_post(SemaphoreP_Object *s) { assert(mask && !signal); signal = 1; }
int32_t SemaphoreP_pend(SemaphoreP_Object *s, uint32_t ticks)
{
    assert(!mask && ticks);
    if (!signal)
        drain(32);
    assert(signal);
    signal = 0;
    return SystemP_SUCCESS;
}
void UART_flushTxFifo(UART_Handle handle)
{
    assert(handle == &uart && !(ier & UART_INTR_THR));
    drain(level);
}
void putchar_(char ch) { consolePutChar(ch); }
void _DebugP_logZone(uint32_t zone, char *fmt, ...)
{
    va_list args;
    va_start(args, fmt);
    vprintf_(fmt, args);
    va_end(args);
}

static void flush(void)
{
    polling = true;
    consoleFlush();
    polling = false;
    wire[sent] = 0;
    assert(!level && !mask && ier == UART_INTR_RHR_CTI && !signal);
}

static void testConsole(void)
{
    consoleInit();
    ier = UART_INTR_RHR_CTI;
    head = tail = UINT32_MAX - 100;
    for (unsigned i = 0; i < 64 + 1024; ++i)
        consolePutChar((char)i);
    assert(sent == 0 && !consoleBlockedUs());
    for (unsigned i = 1088; i < 40000; ++i) {
        immediate = (i / 1000) % 2;
        consolePutChar((char)i);
        if (i % 97 == 0)
            drain(7);
    }
    assert(consoleBlockedUs() && irqs > 1000);
    flush();
    assert(sent == 40000);
    for (unsigned i = 0; i < sent; ++i)
        assert((uint8_t)wire[i] == (uint8_t)i);
}

static void testProfile(void)
{
    /* Cross the low word of the 200 MHz GTC. C75 overlaps startup; neither
     * that interval nor the deferred 10 ms calibration is additive. */
    uint64_t base = UINT32_MAX - 10;
    boot = (struct boot_timing){
        .ddrStart = base, .ddrDone = base, .ddrCheck = base, .dmaStartUs = 19500,
        .dmaReadyUs = 19900, .initUs = 20000, .gtcHz = 200000000, .sdMHz = 50,
        .initCount = base, .sdOpen = base, .sdReady = base, .dmaOpen = base,
        .mountStart = base, .mounted = base, .fileOpen = base, .readStart = base,
    };
    base += 12000 * 200;
    boot.readEnd = boot.parseStart = boot.parsed = base;
    boot.prepareStart = boot.requested = boot.clocked = boot.powered = boot.ramReady = boot.copyStart = base;
    boot.dspLoaded = boot.dmLoaded = boot.launchCount = boot.cacheDone = base;
    boot.dspReleased = boot.sdRestored = boot.flushStart = base;
    shared.dspEntry = base + 200;
    base += 1100 * 200;
    boot.flushed = boot.handoff = base;
    wkup.main = wkup.systemReady = wkup.entry = wkup.request = base;
    wkup.uartReady = wkup.serverReady = wkup.servicesReady = base + 1000 * 200;
    wkup.uartTask = wkup.monitorTask = base + 1200 * 200;
    shared.dspRequest = shared.sumStart = base + 200;
    shared.sumEnd = shared.publish = base + 400;
    wkup.result = base + 1000;
    wkup.calibrationUs = 10000;
    sent = 0;
    reportBootTiming(boot.gtcHz, 5, 5);
    flush();
    assert(strstr(wire, "SBL UART flush: 1.100 ms\r\n"));
    assert(strstr(wire, "DSP round trip: 0.005 ms\r\n"));
    assert(strstr(wire, "C75 vector sum (200 GTC ticks at 200000000 Hz): 0.001 ms\r\n"));
    assert(strstr(wire, "Project boot to C75 result: 33.105 ms\r\n"));
    assert(strstr(wire, "Project boot to all tasks created: 34.300 ms\r\n"));
    assert(!strcmp(wire + sent - 13, "-COMPLETE\r\n\r\n"));
    /* The same 12 ms now includes the SD load, C75 power-up and TIFS
     * verification; the result must not include those intervals twice. */
    boot.romRead = 1;
    boot.ddrDone = boot.ddrCheck = boot.parsed;
    boot.prepareStart = boot.readStart = boot.initCount + 1000 * 200;
    boot.readEnd = boot.parseStart = boot.parsed - 2000 * 200;
    sent = 0;
    reportBootTiming(boot.gtcHz, 5, 5);
    flush();
    assert(strstr(wire, "SRAM authentication and parse: 2.000 ms\r\n"));
    assert(strstr(wire, "Project boot to C75 result: 33.105 ms\r\n"));
    sent = 0;
    reportBootTiming(0, 5, 5);
    flush();
    assert(strstr(wire, "local timings only") && !strstr(wire, "Project boot to"));
}

int main(void)
{
    testConsole();
    testProfile();
}
