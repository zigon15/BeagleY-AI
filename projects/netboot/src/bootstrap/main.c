#include <stdbool.h>
#include <stdint.h>
#include <string.h>
#include "ti_drivers_config.h"
#include "ti_drivers_open_close.h"
#include "console-uart.h"
#include <drivers/bootloader.h>
#include <kernel/dpl/CacheP.h>
#include <kernel/dpl/ClockP.h>
#include <kernel/dpl/HwiP.h>
#include <kernel/dpl/MpuP_armv7.h>
#ifdef ROM_PROBE
/* In Phase 1, C is a second filesystem loader, not the raw recovery image. */
#define RAW_LOADER (LOADER_ID == 1)
#else
#include "ethernet.h"
#include "update.h"
#define RAW_LOADER (LOADER_ID != 0)
static const char *const titles[] = {"Boot Manager", "Test Firmware", "Recovery Firmware"};
#endif

/* AM67 TRM SPRUJB3D, tables 5-4 and 5-22. Preserve the oscillator, MMC
 * port and backup boot settings sampled on this particular board. */
#define PRIMARY_MASK (0xfU << 3)
#define MMCSD_BOOT   (8U << 3)
#define MMC1_PORT    (1U << 9)
#define RAW_MODE     (1U << 7)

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

static uint32_t devstat(void)
{
    return CSL_REG32_RD(CSL_WKUP_CTRL_MMR0_CFG0_BASE + CSL_WKUP_CTRL_MMR_CFG0_MAIN_DEVSTAT);
}

static void report_boot(uint32_t pins)
{
    uint32_t cause = SOC_getWarmResetCauseMcuDomain();
#ifdef ROM_PROBE
    /* Identity comes from the signed binary, never from the MBR or boot pins. */
    static const char *const locations[] = {"A (P3 FAT16)", "B (raw 4 MiB)", "C (P1 FAT32)"};
    DebugP_log("\r\nPhase 1 ROM probe: %s\r\n", locations[LOADER_ID]);
#else
    DebugP_log("\r\nBeagleY-AI %s\r\n", titles[LOADER_ID]);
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
    require((pins & (PRIMARY_MASK | MMC1_PORT)) == (MMCSD_BOOT | MMC1_PORT), "expected MMC1 boot");
    require((pins & RAW_MODE) == (RAW_LOADER ? RAW_MODE : 0U), "loader/DEVSTAT mismatch");
}

#if !defined(ROM_PROBE) && !RAW_LOADER
static const char *project_title(const char *name)
{
    if (!strcmp(name, "netboot"))
        return titles[1];
    if (!strcmp(name, "netboot-alt"))
        return titles[2];
    return name;
}

static void show_menu(bool automatic)
{
    Manifest image;
    const char *title = installed_manifest(&image) ? project_title(image.name) : "none";
    DebugP_log("\r\nInstalled: %s\r\n\r\n", title);
    DebugP_log("  [Enter] Boot installed project now\r\n");
    DebugP_log("  [n]     Network update\r\n");
    DebugP_log("  [l]     Install local recovery\r\n");
    DebugP_log("  [d]     Performance diagnostics\r\n");
    DebugP_log("  [r]     Restart Boot Manager\r\n");
    if (automatic)
        DebugP_log("\r\nAutomatic network update in 3s...\r\n");
}

void update_log(const char *message)
{
    DebugP_log("Update: %s\r\n", message);
}

/* SysConfig routes DebugP through one blocking UART_write per character.
 * Send the whole redraw in one transaction so it can use the TX FIFO. */
void progress_write(const char *text)
{
    UART_Transaction tx;
    UART_Transaction_init(&tx);
    tx.buf = (void *)text;
    tx.count = strlen(text);
    (void)UART_write(gUartHandle[CONFIG_CONSOLE_UART], &tx);
}

void report_lease(uint32_t ip)
{
    DebugP_log("DHCP: %u.%u.%u.%u\r\n", ip >> 24, (ip >> 16) & 255, (ip >> 8) & 255, ip & 255);
}

static bool adma, high_speed;
extern MpuP_Config gMpuConfig;
extern int32_t netboot_sd_high_speed(MMCSD_Handle handle);

_Static_assert(CSL_MCU_MSRAM_256K1_RAM_BASE == 0x79140000U &&
               CSL_MCU_MSRAM_256K1_RAM_SIZE == 2 * TRANSFER_CAPACITY, "MCU bank 1 bounds");

/* A fault cannot be recovered by retrying the same bank on reset. Use
 * polled UART directly on the small abort stack, then halt. */
void HwiP_user_data_abort_handler_c(DFSR dfsr, ADFSR adfsr, uint32_t addr, uint32_t lr, uint32_t spsr)
{
    if (addr - CSL_MCU_MSRAM_256K1_RAM_BASE < CSL_MCU_MSRAM_256K1_RAM_SIZE) {
        uint32_t uart = gUartConfig[CONFIG_CONSOLE_UART].attrs->baseAddr;
        for (const char *s = "\r\nFAIL: MCU SRAM bank 1 access fault\r\n"; *s; ++s) {
            while (!(UART_readLineStatus(uart) & UART_LSR_TX_FIFO_E_MASK)) {}
            UART_putChar(uart, *s);
        }
    }
    for (;;) {}
}

void sram_sync(void *data, uint32_t size)
{
    CacheP_wbInv(data, size, CacheP_TYPE_ALLD);
    __asm__ volatile ("dsb sy" ::: "memory");
}

/* Every boot starts with bank 1 mapped uncached for ECC initialization. */
static void init_buffers(void)
{
    require(gMpuConfig.numRegions < 16, "no MPU region for MCU SRAM");
    require(test_transfer_buffers(), "MCU SRAM bank 1 pattern test");
    MpuP_RegionAttrs attrs = {
        .isEnable = 1, .isCacheable = 1, .isBufferable = 1, .tex = 1,
        .isExecuteNever = 1, .accessPerm = MpuP_AP_ALL_RW
    };
    MpuP_setRegion(gMpuConfig.numRegions, (void *)CSL_MCU_MSRAM_256K1_RAM_BASE,
                   MpuP_RegionSize_256K, &attrs);
}

static void reopen_sd(void)
{
    adma = high_speed = false;
    Drivers_mmcsdClose();
    Drivers_mmcsdOpen();
    MMCSD_Handle card = gMmcsdHandle[CONFIG_SD];
    require(card && MMCSD_getBlockSize(card) == SECTOR && layout_ok(MMCSD_getBlockCount(card)),
            "SD reinitialization");
}

static bool card_io(bool write, uint32_t lba, uint8_t *data, uint32_t blocks)
{
    MMCSD_Config *card = gMmcsdHandle[CONFIG_SD];
    /* Enable ADMA only for owned, cache-line aligned buffers. Journal
     * records, stack objects and the initial layout check stay in PIO. */
    bool dma = adma && blocks > 1 && blocks <= TRANSFER_CAPACITY / SECTOR &&
               (data == transfer_buffer(0) || data == transfer_buffer(1));
    card->object->enableDma = dma;
    int32_t result = write ? MMCSD_write(card, data, lba, blocks) : MMCSD_read(card, data, lba, blocks);
    card->object->enableDma = false;
    if (dma && !write)
        CacheP_inv(data, blocks * SECTOR, CacheP_TYPE_ALLD);
    if (result != SystemP_SUCCESS && (dma || high_speed)) {
        update_log("SD transfer failed; reinitializing in 25 MHz PIO");
        reopen_sd();
    }
    return result == SystemP_SUCCESS;
}

bool card_read(uint32_t lba, void *data, uint32_t blocks)
{
    return card_io(false, lba, data, blocks);
}

bool card_write(uint32_t lba, const void *data, uint32_t blocks)
{
    /* Protect the MBR, local recovery and active P3 even on a bad request. */
    if (!card_write_allowed(lba, blocks))
        return false;
    return card_io(true, lba, (uint8_t *)data, blocks);
}

static uint32_t sd_clock_khz(void)
{
    MMCSD_Config *card = gMmcsdHandle[CONFIG_SD];
    const CSL_mmc_ctlcfgRegs *regs = (const CSL_mmc_ctlcfgRegs *)card->attrs->ctrlBaseAddr;
    uint32_t div = CSL_REG16_FEXT(&regs->CLOCK_CONTROL, MMC_CTLCFG_CLOCK_CONTROL_SDCLK_FRQSEL) |
                   (CSL_REG16_FEXT(&regs->CLOCK_CONTROL, MMC_CTLCFG_CLOCK_CONTROL_SDCLK_FRQSEL_UPBITS) << 8);
    if (!CSL_REG16_FEXT(&regs->CLOCK_CONTROL, MMC_CTLCFG_CLOCK_CONTROL_SD_CLK_ENA))
        return 0;
    return card->attrs->inputClkFreq / (div ? 2U * div : 1U) / 1000U;
}

static void card_info(void)
{
    MMCSD_Config *card = gMmcsdHandle[CONFIG_SD];
    const CSL_mmc_ctlcfgRegs *regs = (const CSL_mmc_ctlcfgRegs *)card->attrs->ctrlBaseAddr;
    uint32_t width = CSL_REG8_FEXT(&regs->HOST_CONTROL1, MMC_CTLCFG_HOST_CONTROL1_DATA_WIDTH) ? 4 : 1;
    DebugP_log("MMC1: %u-bit %u kHz, %s; buffers: 2 x %u KiB\r\n", width, sd_clock_khz(),
               adma ? "ADMA2" : "PIO", TRANSFER_CAPACITY / 1024U);
}

/* Poison every sector so stale data from a previous probe cannot pass. */
static bool compare_read(uint8_t *test, const uint8_t *base)
{
    for (unsigned i = 0; i < TRANSFER_CAPACITY; i += SECTOR)
        test[i] = ~base[i];
    return card_read(LOCAL_LBA, test, TRANSFER_CAPACITY / SECTOR) && !memcmp(base, test, TRANSFER_CAPACITY);
}

static bool probe_dma(void)
{
    MMCSD_Config *card = gMmcsdHandle[CONFIG_SD];
    const CSL_mmc_ctlcfgRegs *regs = (const CSL_mmc_ctlcfgRegs *)card->attrs->ctrlBaseAddr;
    adma = false;
    if (!(regs->CAPABILITIES & CSL_MMC_CTLCFG_CAPABILITIES_ADMA2_SUPPORT_MASK))
        return false;
    /* Verify both SRAM destinations against a PIO read before the first write. */
    for (unsigned i = 0; i < 2; ++i) {
        uint8_t *a = transfer_buffer(i), *b = transfer_buffer(i ^ 1);
        adma = false;
        if (((uintptr_t)a & 127U) || Soc_getPhyAddr((uintptr_t)a) != (uintptr_t)a ||
            !card_read(LOCAL_LBA, b, TRANSFER_CAPACITY / SECTOR))
            return false;
        adma = true;
        if (!compare_read(a, b)) {
            if (adma)  /* I/O errors already reset the controller in card_io. */
                reopen_sd();
            return false;
        }
    }
    return true;
}

static void toggle_speed(void)
{
    bool restore_dma = adma;
    adma = false;
    if (high_speed) {
        reopen_sd();
    } else {
        /* Compare the same immutable data at both speeds before enabling
         * either writes or ADMA2. Keep the validated PIO baseline in RAM. */
        uint8_t *base = transfer_buffer(0), *test = transfer_buffer(1);
        if (!card_read(LOCAL_LBA, base, TRANSFER_CAPACITY / SECTOR) ||
            netboot_sd_high_speed(gMmcsdHandle[CONFIG_SD]) != SystemP_SUCCESS ||
            sd_clock_khz() != 50000 || !compare_read(test, base)) {
            update_log("SD High Speed unavailable or read mismatch; restoring 25 MHz");
            reopen_sd();
        } else {
            high_speed = true;
        }
    }
    if (restore_dma && !probe_dma()) {
        update_log("ADMA2 speed test failed; restoring 25 MHz");
        reopen_sd();
        if (!probe_dma())
            update_log("ADMA2 unavailable; using PIO");
    }
}

static void benchmark_sd(void)
{
    bool restore = adma;
    for (unsigned mode = 0; mode < 2; ++mode) {
        adma = false;
        if (mode && !probe_dma()) {
            update_log("ADMA2 read probe failed");
            return;
        }
        card_info();
        for (unsigned bytes = 8U * 1024U; bytes <= TRANSFER_CAPACITY; bytes *= 2) {
            uint64_t start = microseconds();
            for (uint32_t pos = 0; pos < (4U << 20); pos += bytes)
                if (!card_read(PROJECT_LBA + pos / SECTOR, transfer_buffer(0), bytes / SECTOR)) {
                    update_log("SD benchmark failed");
                    return;
                }
            uint64_t elapsed = microseconds() - start;
            DebugP_log("%u KiB blocks\r\n", bytes / 1024U);
            report_rate("Sequential read", 4U << 20, elapsed);
        }
    }
    adma = restore;
}
#endif

static uint8_t get_key(UART_Handle uart, bool automatic)
{
    uint8_t key;
    UART_Transaction rx;
    UART_Transaction_init(&rx);
    rx.buf = &key;
    rx.count = 1;
    if (automatic)
        rx.timeout = ClockP_usecToTicks(3000000);
    int32_t status = UART_read(uart, &rx);
    if (automatic && status == SystemP_TIMEOUT)
        return 'n';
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

#if !defined(ROM_PROBE) && !RAW_LOADER
static void diagnostics(UART_Handle uart)
{
    for (;;) {
        card_info();
        DebugP_log("[1] Network RX (no install)  [2] SHA-256  [3] HMAC-SHA256\r\n");
        DebugP_log("[4] SD read sweep  [5] Last timings  [s] Retest MCU SRAM\r\n");
        DebugP_log("[p] Toggle PIO/ADMA2  [h] Toggle/test 50 MHz  [m] Boot Manager\r\n");
        switch (get_key(uart, false)) {
        case '1':
            if (!network_benchmark())
                update_log("RX benchmark failed");
            break;
        case '2': hash_benchmark(false); break;
        case '3': hash_benchmark(true); break;
        case '4': benchmark_sd(); break;
        case '5': report_metrics(); break;
        case 'h': toggle_speed(); break;
        case 's':
            require(test_transfer_buffers(), "MCU SRAM bank 1 pattern test");
            update_log("MCU SRAM test passed");
            break;
        case 'p':
            if (adma)
                adma = false;
            else if (!probe_dma())
                update_log("ADMA2 unavailable; using PIO");
            break;
        case 'm': return;
        }
    }
}
#endif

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
        while (get_key(uart, false) != 'r') {}
    } else {
        DebugP_log("Press 'b' to select raw boot and warm reset to B.\r\n");
        while (get_key(uart, false) != 'b') {}
        select_mode(pins | RAW_MODE);
    }
#elif RAW_LOADER
    Drivers_mmcsdOpen();
    uint8_t sector[SECTOR] __attribute__((aligned(128)));
    MMCSD_Handle card = gMmcsdHandle[CONFIG_SD];
    require(card && MMCSD_getBlockSize(card) == SECTOR &&
            MMCSD_read(card, sector, RAW_LBA, 1) == SystemP_SUCCESS &&
            sector[0] == 0x30 && sector[1] == 0x82, "raw SD read after warm reset");
    Drivers_mmcsdClose();
    DebugP_log("SD: OK (SRAM only)\r\n");
    DebugP_log("\r\n  [m] Return to Boot Manager\r\n"
               "  [r] Restart firmware\r\n");
    for (;;) {
        uint8_t key = get_key(uart, false);
        if (key == 'r')
            break;
        if (key == 'm' || key == 'a') {
            select_mode(pins & ~RAW_MODE);
            break;
        }
    }
#else
    Drivers_mmcsdOpen();
    MMCSD_Handle card = gMmcsdHandle[CONFIG_SD];
    require(card && MMCSD_getBlockSize(card) == SECTOR, "MMC1 open/sector size");
    uint32_t blocks = MMCSD_getBlockCount(card);
    require(layout_ok(blocks), "SD layout; flash netboot using flash.py");
    init_buffers();
    if (!probe_dma())
        update_log("ADMA2 unavailable; using PIO");
    toggle_speed();
    card_info();
    uint32_t root_blocks = blocks - ROOT_LBA;
    DebugP_log("SD: OK (SRAM only). Netboot protocol v4: P3 updater LBA %u, P1 project LBA %u, P2 rootfs %u.%u MiB.\r\n",
               FAT_LBA, PROJECT_LBA, root_blocks / 2048U, (root_blocks % 2048U) * 10U / 2048U);
    bool automatic = true;
    for (;;) {
        show_menu(automatic);
        uint8_t key = get_key(uart, automatic);
        automatic = false;
        if (key == 'r' || key == 'a')
            break;
        bool updated = false;
        switch (key) {
        case '\r':
        case '\n':
        case 'b':
            break;
        case 'd':
            diagnostics(uart);
            continue;
        case 'l':
            if (!restore_local()) {
                update_log("local recovery installation failed");
                continue;
            }
            updated = true;
            break;
        case 'n':
            updated = network_update();
            if (!updated)
                update_log("network unavailable or update failed; checking installed project");
            break;
        default:
            continue;
        }
        Manifest image;
        if (!(updated ? boot_verified(&image) : cached(&image))) {
            update_log("no verified installation; press 'n' for network or 'l' for recovery");
            continue;
        }
        DebugP_log("Booting %s\r\n", project_title(image.name));
        select_mode(pins | RAW_MODE);
        break;
    }
    Drivers_mmcsdClose();
#endif
    DebugP_log("Warm reset -> %s\r\n", (devstat() & RAW_MODE) ? "raw" : "FAT");
    UART_flushTxFifo(uart);
    /* MCU warm reset also resets MAIN; a MAIN-only reset would not suffice. */
    SOC_generateSwWarmResetMcuDomain();
    ClockP_usleep(1000000);
    require(0, "warm reset did not take effect");
    return 0;
}
