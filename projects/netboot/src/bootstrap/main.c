/* SRAM-only test and recovery loaders, also used by the ROM boot probes.
 * The permanent P3 Boot Manager has its own entry point in src/rtos. */
#include <stdbool.h>
#include <stdint.h>
#include "ti_drivers_config.h"
#include "ti_drivers_open_close.h"
#include "console-uart.h"
#include <drivers/bootloader.h>
#include <kernel/dpl/ClockP.h>
#include "boot-mode.h"

#ifdef ROM_PROBE
/* In Phase 1, C is a second filesystem loader. */
#define RAW_LOADER (LOADER_ID == 1)
#else
#include "layout.h"
_Static_assert(LOADER_ID == 1 || LOADER_ID == 2, "expected test or recovery firmware");
#define RAW_LOADER 1
#endif

static void require(int success, const char *what)
{
    if (!success) {
        DebugP_log("FAIL: %s. Power cycle to retry.\r\n", what);
        UART_flushTxFifo(gUartHandle[CONFIG_CONSOLE_UART]);
        for (;;) {
            __asm__ volatile ("wfi");
        }
    }
}

static void report_boot(uint32_t pins)
{
    uint32_t cause = SOC_getWarmResetCauseMcuDomain();
#ifdef ROM_PROBE
    /* Identity comes from the signed binary, never from the MBR or boot pins. */
    static const char *const locations[] = {"A (P3 FAT16)", "B (raw 4 MiB)", "C (P1 FAT32)"};
    DebugP_log("\r\nPhase 1 ROM probe: %s\r\n", locations[LOADER_ID]);
#else
    DebugP_log("\r\nBeagleY-AI %s\r\n", LOADER_ID == 1 ? "Test Firmware" : "Recovery Firmware");
#endif
    DebugP_log("DEVSTAT=0x%08x (%s) RST_SRC=0x%08x (%s)\r\n", pins,
               (pins & RAW_MODE) ? "raw" : "filesystem", cause,
               (cause & CSL_MCU_CTRL_MMR_CFG0_RST_SRC_SW_MCU_WARMRST_MASK)
                   ? "software MCU warm reset" : "power-on or other reset");
    /* Clear only the sticky bit we test, so it cannot mask a different reset. */
    SOC_clearResetCauseMainMcuDomain(cause & CSL_MCU_CTRL_MMR_CFG0_RST_SRC_SW_MCU_WARMRST_MASK);

    /* Tables 5-69 and 5-58. Report the ROM's actual selection independently
     * of the requested boot mode and the identity compiled into this image. */
    uint32_t index = CSL_REG32_RD(0x43c7f290U);
    if (index < 2U) {
        uint32_t table = 0x43c7f298U + 512U * index;
        uint32_t mode = CSL_REG32_RD(table + 404U);
        DebugP_log("ROM table=%u mode=0x%08x (%s) rawIndex=%u\r\n", index, mode,
                   mode == 0x1144d091U ? "filesystem" : mode == 0x1144c180U ? "raw" : "unknown",
                   CSL_REG32_RD(table + 416U));
    } else {
        DebugP_log("ROM table index unavailable: 0x%08x\r\n", index);
    }
    require(mmc1Boot(pins), "expected MMC1 boot");
    require((pins & RAW_MODE) == (RAW_LOADER ? RAW_MODE : 0U), "loader/DEVSTAT mismatch");
}

static uint8_t get_key(UART_Handle uart)
{
    uint8_t key;
    UART_Transaction rx;
    UART_Transaction_init(&rx);
    rx.buf = &key;
    rx.count = 1;
    int32_t status = UART_read(uart, &rx);
    require(status == SystemP_SUCCESS && rx.count == 1, "UART read");
    return key;
}

static void select_mode(uint32_t value)
{
    SOC_setDevStat(value);
    __asm__ volatile ("dsb sy" ::: "memory");
    uint32_t actual = devstat();
    DebugP_log("DEVSTAT readback=0x%08x\r\n", actual);
    require(actual == value, "DEVSTAT write");
}

int main(void)
{
    /* Neither error can be logged before the system firmware enables MAIN_UART0. */
    if (Bootloader_socWaitForFWBoot() != SystemP_SUCCESS ||
        Bootloader_socOpenFirewalls() != SystemP_SUCCESS) {
        for (;;) {}
    }
    System_init();
    configureConsoleUart();
    Drivers_uartOpen();
    UART_Handle uart = gUartHandle[CONFIG_CONSOLE_UART];
    if (uart == NULL) {
        for (;;) {}
    }

    uint32_t pins = devstat();
    report_boot(pins);
#ifdef ROM_PROBE
    if (RAW_LOADER) {
        /* This reset tests retention. Do not even rewrite the current value. */
        DebugP_log("Press 'r' to warm reset without changing DEVSTAT, or power cycle for FAT.\r\n");
        while (get_key(uart) != 'r') {}
    } else {
        DebugP_log("Press 'b' to select raw boot and warm reset to B.\r\n");
        while (get_key(uart) != 'b') {}
        select_mode(pins | RAW_MODE);
    }
#else
    Drivers_mmcsdOpen();
    uint8_t sector[512] __attribute__((aligned(128)));
    MMCSD_Handle card = gMmcsdHandle[CONFIG_SD];
    require(card && MMCSD_getBlockSize(card) == sizeof(sector) &&
            MMCSD_read(card, sector, RAW_LBA, 1) == SystemP_SUCCESS &&
            sector[0] == 0x30 && sector[1] == 0x82, "raw SD read after warm reset");
    Drivers_mmcsdClose();
    DebugP_log("SD: OK (SRAM only)\r\n");
    DebugP_log("\r\n  [m] Return to Boot Manager\r\n"
               "  [r] Restart firmware\r\n");
    for (;;) {
        uint8_t key = get_key(uart);
        if (key == 'r')
            break;
        if (key == 'm' || key == 'a') {
            select_mode(pins & ~RAW_MODE);
            break;
        }
    }
#endif
    DebugP_log("Warm reset -> %s\r\n", (devstat() & RAW_MODE) ? "raw" : "FAT");
    UART_flushTxFifo(uart);
    /* MCU warm reset also resets MAIN; a MAIN-only reset would not suffice. */
    SOC_generateSwWarmResetMcuDomain();
    ClockP_usleep(1000000);
    require(0, "warm reset did not take effect");
    return 0;
}
