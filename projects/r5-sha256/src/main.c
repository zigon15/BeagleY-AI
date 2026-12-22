#include <stdarg.h>
#include <string.h>
#include <drivers/bootloader.h>
#include <kernel/dpl/CacheP.h>
#include <kernel/dpl/ClockP.h>
#include <kernel/dpl/MpuP_armv7.h>
#include <kernel/nortos/dpl/common/printf.h>
#include "ti_drivers_config.h"
#include "console-uart.h"
#include <kernel/dpl/HwiP.h>
#include "lab.h"

void HwiP_user_data_abort_handler_c(DFSR dfsr, ADFSR adfsr, uint32_t addr, uint32_t lr, uint32_t spsr)
{
    if (shaProbeAbort(addr, dfsr.status, dfsr.rw, spsr))
        return;
    for (;;) {}
}

extern MpuP_Config gMpuConfig;
static UART_Handle uart;
static uint32_t port;
static uint64_t source[CAPACITY / 8] __attribute__((section(".bulk_tx"), aligned(128)));
RxBank rxBank __attribute__((section(".bulk_rx"), aligned(128)));
uint8_t *const input = (uint8_t *)source;
uint8_t *const output = (uint8_t *)&rxBank;
_Static_assert(sizeof(source) + sizeof(rxBank) == CSL_MCU_MSRAM_256K1_RAM_SIZE, "MCU SRAM bank 1");

uint64_t nowUs(void)
{
    return ClockP_getTimeUsec();
}

void print(const char *format, ...)
{
    char line[512];
    va_list args;
    va_start(args, format);
    vsnprintf(line, sizeof(line), format, args);
    va_end(args);
    UART_Transaction tx;
    UART_Transaction_init(&tx);
    tx.buf = line;
    tx.count = strlen(line);
    UART_write(uart, &tx);
}

bool cancelled(void)
{
    uint8_t ch;
    while (UART_getChar(port, &ch))
        if (ch == 3)
            return true;
    return false;
}

void resetToManager(void)
{
    uintptr_t reg = CSL_WKUP_CTRL_MMR0_CFG0_BASE + CSL_WKUP_CTRL_MMR_CFG0_MAIN_DEVSTAT;
    uint32_t pins = CSL_REG32_RD(reg), next;
    if (!managerPins(pins, &next)) {
        print("@WARN Boot Manager reset requires netboot raw MMC1 mode\r\n");
        return;
    }
    SOC_setDevStat(next);
    __asm__ volatile ("dsb sy" ::: "memory");
    if (CSL_REG32_RD(reg) == next) {
        stopAccelerator();
        print("@INFO Warm reset -> Boot Manager\r\n");
        UART_flushTxFifo(uart);
        SOC_generateSwWarmResetMcuDomain();
        ClockP_usleep(1000000);
    }
    SOC_setDevStat(pins);
    print("@ERROR Boot Manager reset failed; restored original boot pins\r\n");
}

int main(void)
{
    if (Bootloader_socWaitForFWBoot() != SystemP_SUCCESS ||
        Bootloader_socOpenFirewalls() != SystemP_SUCCESS)
        return 1;
    System_init();
    configureConsoleUart();
    Drivers_uartOpen();
    uart = gUartHandle[CONFIG_CONSOLE_UART];
    if (!uart)
        return 1;
    port = gUartConfig[CONFIG_CONSOLE_UART].attrs->baseAddr;
    print("\r\n\r\n----- STARTUP r5-sha256 -----\r\n");
    print("@INFO WKUP R5F %u MHz, SRAM only\r\n", (unsigned)(SOC_getSelfCpuClk() / 1000000U));

    /* Initialize full ECC words while uncached, then use the same cache
     * policy as netboot for both the reference and the accelerator. */
    for (unsigned i = 0; i < CAPACITY / 8; ++i) {
        ((volatile uint64_t *)source)[i] = 0;
        ((volatile uint64_t *)rxBank.ecc)[i] = 0;
    }
    __asm__ volatile ("dsb sy" ::: "memory");
    if (gMpuConfig.numRegions < 16) {
        MpuP_RegionAttrs attrs = {
            .isEnable = 1, .isCacheable = 1, .isBufferable = 1, .tex = 1,
            .isExecuteNever = 1, .accessPerm = MpuP_AP_ALL_RW
        };
        MpuP_setRegion(gMpuConfig.numRegions, input, MpuP_RegionSize_256K, &attrs);
    } else {
        print("@WARN SRAM uncached; no spare MPU region\r\n");
    }
    if (!bindBuffers(input, output))
        return 1;
    print("@INFO Type help for commands. Ctrl+C stops a test.\r\nsha256> ");
    for (;;) {
        uint8_t ch;
        if (UART_getChar(port, &ch))
            consoleInput(ch);
    }
}
