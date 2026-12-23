/* MMC1 belongs to the Boot Manager until the next ROM boot. */
#include <string.h>
#include "ti_drivers_open_close.h"
#include "sd_high_speed.h"
#include "sd.h"
#include "update.h"
#include "ethernet.h"
#ifdef NETBOOT_RTOS
#include "pipeline.h"
#endif

static bool adma;
static unsigned mhz, tap;

void sd_close(void)
{
    adma = false;
    mhz = tap = 0;
    Drivers_mmcsdClose();
    /* Even a failed MMCSD_open can have issued CMD11. The ROM expects
     * 3.3 V, and a soft controller reset alone doesn't reset the card. */
    if (Sbl_sdPowerDown()) {
        Sbl_sdRestore();
        ClockP_usleep(5000);
    }
}

static uint32_t open_card(unsigned ceiling)
{
    Sbl_sdBegin(ceiling);
    MMCSD_Handle card = MMCSD_open(CONFIG_SD, &gMmcsdParams[CONFIG_SD]);
    gMmcsdHandle[CONFIG_SD] = card;
    if (!card || MMCSD_getBlockSize(card) != SECTOR)
        return 0;
    uint32_t blocks = MMCSD_getBlockCount(card);
    return layout_ok(blocks) ? blocks : 0;
}

static void recover(void)
{
    /* Never retry an ambiguous write. Return failure to the installer so
     * its journal remains pending; leave subsequent I/O in safe PIO mode.
     * Don't use the bulk buffers here: verification may still own them. */
    report_log('W', "SD I/O failed; reinitializing in 25 MHz PIO");
    sd_close();
    if (open_card(25))
        mhz = 25;
    else {
        sd_close();
        report_log('E', "SD unavailable; restart Boot Manager");
    }
}

static bool transfer(bool write, uint32_t lba, uint8_t *data, uint32_t blocks, bool dma)
{
    MMCSD_Config *card = gMmcsdHandle[CONFIG_SD];
    if (!card)
        return false;
    card->object->enableDma = dma;
    int32_t result = write ? MMCSD_write(card, data, lba, blocks) : MMCSD_read(card, data, lba, blocks);
    card->object->enableDma = false;
    if (dma && !write) {
#ifdef NETBOOT_RTOS
        if (stream_dma(data, blocks * SECTOR))
            __asm__ volatile ("dsb sy" ::: "memory");
        else
#endif
            CacheP_inv(data, blocks * SECTOR, CacheP_TYPE_ALLD);
    }
    return result == SystemP_SUCCESS;
}

static bool card_io(bool write, uint32_t lba, uint8_t *data, uint32_t blocks)
{
    /* Metadata, stack objects and initial layout checks always use PIO. */
    bool dma = adma && blocks > 1 && blocks <= TRANSFER_CAPACITY / SECTOR &&
               (data == transfer_buffer(0) || data == transfer_buffer(1));
#ifdef NETBOOT_RTOS
    if (adma && blocks > 1 && blocks <= STREAM_BYTES / SECTOR) {
        uint32_t bytes = blocks * SECTOR;
        if (pipeline_dma(data, bytes) || (!write && stream_dma(data, bytes)))
            dma = true;
    }
#endif
    bool ok = transfer(write, lba, data, blocks, dma);
    if (!ok && (dma || mhz > 25))
        recover();
    return ok;
}

bool card_read(uint32_t lba, void *data, uint32_t blocks)
{
    return card_io(false, lba, data, blocks);
}

bool card_write(uint32_t lba, const void *data, uint32_t blocks)
{
    return mhz && card_write_allowed(lba, blocks) && card_io(true, lba, (uint8_t *)data, blocks);
}

static const CSL_mmc_ctlcfgRegs *registers(void)
{
    MMCSD_Config *card = gMmcsdHandle[CONFIG_SD];
    return (const CSL_mmc_ctlcfgRegs *)card->attrs->ctrlBaseAddr;
}

static uint32_t sd_clock_khz(void)
{
    MMCSD_Config *card = gMmcsdHandle[CONFIG_SD];
    const CSL_mmc_ctlcfgRegs *regs = registers();
    uint32_t div = CSL_REG16_FEXT(&regs->CLOCK_CONTROL, MMC_CTLCFG_CLOCK_CONTROL_SDCLK_FRQSEL) |
                   (CSL_REG16_FEXT(&regs->CLOCK_CONTROL, MMC_CTLCFG_CLOCK_CONTROL_SDCLK_FRQSEL_UPBITS) << 8);
    if (!CSL_REG16_FEXT(&regs->CLOCK_CONTROL, MMC_CTLCFG_CLOCK_CONTROL_SD_CLK_ENA))
        return 0;
    return card->attrs->inputClkFreq / (div ? 2U * div : 1U) / 1000U;
}

void sd_info(void)
{
    if (!mhz) {
        report_log('W', "MMC1 unavailable");
        return;
    }
    const CSL_mmc_ctlcfgRegs *regs = registers();
    uint32_t width = CSL_REG8_FEXT(&regs->HOST_CONTROL1, MMC_CTLCFG_HOST_CONTROL1_DATA_WIDTH) ? 4 : 1;
    const char *mode = mhz == 200 ? "SDR104" : mhz == 100 ? "SDR50" : mhz == 50 ? "High Speed" : "Default";
    report_log('I', "MMC1: %s, %u MHz, %u-bit, %s, ITAP %u",
               mode, sd_clock_khz() / 1000, width, adma ? "ADMA2" : "PIO", tap);
}

/* Compare immutable recovery sectors. Poison each sector before the read
 * so a stale buffer or an incomplete DMA cannot pass the comparison. */
static bool compare_read(uint8_t *test, const uint8_t *base, bool dma)
{
    for (unsigned i = 0; i < TRANSFER_CAPACITY; i += SECTOR)
        test[i] = ~base[i];
    return transfer(false, LOCAL_LBA, test, TRANSFER_CAPACITY / SECTOR, dma) &&
           !memcmp(base, test, TRANSFER_CAPACITY);
}

static bool dma_supported(void)
{
    return registers()->CAPABILITIES & CSL_MMC_CTLCFG_CAPABILITIES_ADMA2_SUPPORT_MASK;
}

static bool probe_dma(void)
{
    uint8_t *a = transfer_buffer(0), *b = transfer_buffer(1);
    if (!dma_supported() || (((uintptr_t)a | (uintptr_t)b) & 127U) ||
        Soc_getPhyAddr((uintptr_t)a) != (uintptr_t)a || Soc_getPhyAddr((uintptr_t)b) != (uintptr_t)b)
        return false;
    if (!transfer(false, LOCAL_LBA, a, TRANSFER_CAPACITY / SECTOR, false) ||
        !compare_read(b, a, true) || !compare_read(a, b, true))
        return false;
#ifdef NETBOOT_RTOS
    if (ddrReady) {
        for (unsigned i = 0; i < 2; ++i) {
            uint8_t *dest = readbackBuffer(i);
            if (Soc_getPhyAddr((uintptr_t)dest) != (uintptr_t)dest || !compare_read(dest, a, true))
                return false;
            dest = streamBuffer(i);
            if (Soc_getPhyAddr((uintptr_t)dest) != (uintptr_t)dest || !compare_read(dest, a, true))
                return false;
        }
    }
#endif
    return true;
}

static uint32_t select_speed(unsigned ceiling, bool use_dma)
{
    for (;;) {
        uint32_t blocks = open_card(ceiling);
        unsigned selected = 0;
        uint8_t *base = transfer_buffer(0);
        if (blocks && sd_clock_khz() == 25000 &&
            transfer(false, LOCAL_LBA, base, TRANSFER_CAPACITY / SECTOR, false)) {
            selected = Sbl_sdSelect(gMmcsdHandle[CONFIG_SD], &tap);
            bool test_dma = use_dma && dma_supported();
            if (selected && selected <= ceiling && sd_clock_khz() == selected * 1000 &&
                compare_read(transfer_buffer(1), base, false) && (!test_dma || probe_dma())) {
                mhz = selected;
                adma = test_dma;
                return blocks;
            }
        }
        sd_close();
        if (selected && selected < ceiling)
            ceiling = selected;
        if (ceiling > 25)
            ceiling /= 2;
        else if (use_dma)
            use_dma = false;
        else
            return 0;
        report_log('W', "MMC1 setup or read test failed; retrying at up to %u MHz%s",
                   ceiling, use_dma ? "" : " PIO");
    }
}

uint32_t sd_open(void)
{
    return select_speed(200, true);
}

void sd_toggle_speed(void)
{
    unsigned ceiling = mhz > 25 ? 25 : 200;
    bool use_dma = adma;
    sd_close();
    if (!select_speed(ceiling, use_dma))
        report_log('E', "SD reinitialization failed");
}

void sd_toggle_dma(void)
{
    if (adma)
        adma = false;
    else if (!mhz || !dma_supported())
        report_log('W', "ADMA2 unavailable");
    else if (probe_dma())
        adma = true;
    else
        recover();
}

void sd_benchmark(void)
{
    bool restore = adma;
    for (unsigned mode = 0; mode < 2; ++mode) {
        adma = false;
        if (mode)
            sd_toggle_dma();
        if (!mhz || (mode && !adma))
            return;
        report_begin("SD sequential read (4 MiB per size)");
        sd_info();
        for (unsigned bytes = 8U * 1024U; bytes <= TRANSFER_CAPACITY; bytes *= 2) {
            uint64_t start = microseconds();
            for (uint32_t pos = 0; pos < (4U << 20); pos += bytes)
                if (!card_read(PROJECT_LBA + pos / SECTOR, transfer_buffer(0), bytes / SECTOR)) {
                    report_log('E', "SD benchmark failed");
                    report_end();
                    return;
                }
            uint64_t elapsed = microseconds() - start;
            report_log('I', "%u KiB blocks", bytes / 1024U);
            report_rate("Sequential read", 4U << 20, elapsed);
        }
        report_end();
    }
    adma = restore;
}
