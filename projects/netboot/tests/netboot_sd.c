/* Simulate MMC1 registers, SD responses and the power GPIOs. Compile the
 * real voltage, tuning, speed selection and I/O fallback paths below. */
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "ti_drivers_open_close.h"
#include <drivers/mmcsd/mmcsd_priv.h>
#include "sd_high_speed.h"
#include "update.h"

static CSL_mmc_ctlcfgRegs regs;
static CSL_mmc_sscfgRegs phy;
static MMCSD_Attrs attrs = {.inputClkFreq = 200000000, .supportedModes = MMCSD_SUPPORT_SD_HS};
static MMCSD_SdDeviceData data = {.specVersion = 2};
static MMCSD_Object object = {.isHC = true, .sdData = &data};
static MMCSD_Config card = {.attrs = &attrs, .object = &object};
MMCSD_Handle gMmcsdHandle[1];
MMCSD_Params gMmcsdParams[1];
static uint8_t buffers[2][TRANSFER_CAPACITY] __attribute__((aligned(128)));
static unsigned now, restores, writes, speed, corrupt_at, tune_limit, card_limit;
static bool low_voltage, powered = true, fail_cmd11, fail_dma, fail_write;
static uint32_t response[16], word;

/* The SDK declares this inline even when the target UDMA library is absent. */
void Udma_updateDruRegs(uint32_t id, void *nrt, void *rt) { assert(0); }

static void gpio(unsigned pin, bool high)
{
    if (pin == SD_POWER_PIN) {
        if (high) {
            assert(!low_voltage);
            ++restores;
        }
        powered = high;
    } else {
        assert(pin == SD_IO_3V3_PIN && high != powered);
        low_voltage = !high;
        regs.PRESENTSTATE = 15U << 20;
    }
}

static int MMCSD_transfer(MMCSD_Handle handle, MMCSD_Transaction *cmd)
{
    assert(cmd->cmd == MMCSD_SD_CMD(11) && !low_voltage);
    regs.PRESENTSTATE = 0;
    return fail_cmd11 ? SystemP_FAILURE : SystemP_SUCCESS;
}

static void MMCSD_halSendCommand(uint32_t base, MMCSD_Transaction *cmd)
{
    static const uint8_t tuning[64] = {
        0xff,0x0f,0xff,0x00,0xff,0xcc,0xc3,0xcc,0xc3,0x3c,0xcc,0xff,0xfe,0xff,0xfe,0xef,
        0xff,0xdf,0xff,0xdd,0xff,0xfb,0xff,0xfb,0xbf,0xff,0x7f,0xff,0x77,0xf7,0xbd,0xef,
        0xff,0xf0,0xff,0xf0,0x0f,0xfc,0xcc,0x3c,0xcc,0x33,0xcc,0xcf,0xff,0xef,0xff,0xee,
        0xff,0xfd,0xff,0xfd,0xdf,0xff,0xbf,0xff,0xbb,0xff,0xf7,0xff,0xf7,0x7f,0x7b,0xde,
    };
    memset(response, 0, sizeof(response));
    word = 0;
    regs.NORMAL_INTR_STS = CSL_MMC_CTLCFG_NORMAL_INTR_STS_BUF_RD_READY_MASK |
                           CSL_MMC_CTLCFG_NORMAL_INTR_STS_XFER_COMPLETE_MASK;
    if (cmd->cmd == MMCSD_SD_CMD(6)) {
        uint8_t *status = (uint8_t *)response;
        status[13] = card_limit == 200 ? 15 : card_limit == 100 ? 7 : card_limit == 50 ? 3 : 1;
        status[16] = cmd->arg & 15;
    } else {
        assert(cmd->cmd == MMCSD_SD_CMD(19) && low_voltage);
        unsigned t = phy.PHY_CTRL_4_REG & 31;
        if (speed <= tune_limit && t >= 10 && t <= 20)
            memcpy(response, tuning, sizeof(tuning));
    }
}

static int MMCSD_halSetBusFreq(uint32_t base, uint32_t input, uint32_t output, uint32_t bypass)
{
    speed = output / 1000000;
    assert((speed <= 50 || low_voltage) && powered);
    regs.CLOCK_CONTROL = ((input / (2 * output)) << 8) | 4;
    return SystemP_SUCCESS;
}

#undef CSL_MMCSD1_CTL_CFG_BASE
#undef CSL_MMCSD1_SS_CFG_BASE
#define CSL_MMCSD1_CTL_CFG_BASE (attrs.ctrlBaseAddr)
#define CSL_MMCSD1_SS_CFG_BASE (attrs.ssBaseAddr)
static uint32_t read_reg(const volatile uint32_t *addr)
{
    return addr == &regs.DATA_PORT ? response[word++] : *addr;
}
#undef CSL_REG32_RD
#define CSL_REG32_RD(addr) read_reg(addr)
#define GPIO_pinWriteLow(base, pin) gpio(pin, false)
#define GPIO_pinWriteHigh(base, pin) gpio(pin, true)
#define ClockP_getTimeUsec() (now++)
#define ClockP_usleep(us) (now += (us))
#define MMCSD_initTransaction(cmd) memset(cmd, 0, sizeof(*(cmd)))
#define MMCSD_halNormalIntrStatusClear(base, mask) ((void)0)
#define MMCSD_halErrorIntrStatusClear(base, mask) ((void)0)
#define MMCSD_halNormalIntrStatusEnable(base, mask) ((void)(mask))
#define MMCSD_halErrorIntrStatusEnable(base, mask) ((void)0)
#define MMCSD_halLinesResetCmd(base) ((void)0)
#define MMCSD_halLinesResetDat(base) ((void)0)
#include "sd_high_speed.inc"

MMCSD_Handle MMCSD_open(uint32_t index, const MMCSD_Params *params)
{
    assert(!low_voltage && powered && !gMmcsdHandle[0]);
    assert(phy.PHY_CTRL_4_REG == 0 && phy.PHY_CTRL_5_REG == 0);
    MMCSD_halSetBusFreq(0, attrs.inputClkFreq, 25000000, 0);
    data.ocr = card_limit > 50 ? Sbl_sdOcrArgument(&card) & (1U << 24) : 0;
    return Sbl_sdVoltage(&card, NULL) == SystemP_SUCCESS ? &card : NULL;
}

void Drivers_mmcsdClose(void)
{
    gMmcsdHandle[0] = NULL;
    if (!low_voltage)
        phy.PHY_CTRL_4_REG = phy.PHY_CTRL_5_REG = 0;
}

int32_t MMCSD_read(MMCSD_Handle h, uint8_t *buf, uint32_t lba, uint32_t n)
{
    assert(lba == LOCAL_LBA && h == &card && powered);
    memset(buf, 0xa5, n * SECTOR);
    if (speed == corrupt_at || (object.enableDma && fail_dma))
        buf[0] ^= 1;
    return SystemP_SUCCESS;
}

int32_t MMCSD_write(MMCSD_Handle h, uint8_t *buf, uint32_t lba, uint32_t n)
{
    ++writes;
    return fail_write ? SystemP_FAILURE : SystemP_SUCCESS;
}

bool layout_ok(uint32_t count) { return count == END_LBA; }
bool card_write_allowed(uint32_t lba, uint32_t blocks) { return lba == PROJECT_LBA; }
uint8_t *transfer_buffer(unsigned i) { return buffers[i]; }
void report_begin(const char *title) {}
void report_log(char level, const char *format, ...) {}
void report_end(void) {}
uint64_t microseconds(void) { return now; }
void report_rate(const char *label, uint64_t bytes, uint64_t usec) {}
#define MMCSD_getBlockSize(card) SECTOR
#define MMCSD_getBlockCount(card) END_LBA
#define Soc_getPhyAddr(addr) (addr)
#define CacheP_inv(addr, bytes, type) ((void)0)
#undef DebugP_log
#define DebugP_log(...) do { if (0) printf(__VA_ARGS__); } while (0)
#include "sd.c"

int main(void)
{
    attrs.ctrlBaseAddr = (uintptr_t)&regs;
    attrs.ssBaseAddr = (uintptr_t)&phy;
    regs.CAPABILITIES = CSL_MMC_CTLCFG_CAPABILITIES_SDR50_SUPPORT_MASK |
                        CSL_MMC_CTLCFG_CAPABILITIES_SDR104_SUPPORT_MASK |
                        CSL_MMC_CTLCFG_CAPABILITIES_HIGH_SPEED_SUPPORT_MASK |
                        CSL_MMC_CTLCFG_CAPABILITIES_ADMA2_SUPPORT_MASK;
    card_limit = tune_limit = 200;
    assert(sd_open() && mhz == 200 && adma && low_voltage && tap == 15 && !writes);
    sd_toggle_speed();
    assert(mhz == 25 && adma && !low_voltage && restores == 1);
    sd_toggle_speed();
    assert(mhz == 200 && tap == 15);
    sd_close();
    assert(!low_voltage && restores == 2);

    tune_limit = 100;
    assert(sd_open() && mhz == 100 && tap == 15 && restores == 3);
    sd_close();
    tune_limit = 200;
    corrupt_at = 200;
    assert(sd_open() && mhz == 100 && adma);
    sd_close();
    corrupt_at = 0;
    fail_cmd11 = true;
    unsigned before = restores;
    assert(sd_open() && mhz == 50 && !low_voltage && restores == before + 2);
    sd_close();
    fail_cmd11 = false;
    card_limit = 25;
    assert(sd_open() && mhz == 25 && !low_voltage);
    sd_close();
    card_limit = 200;
    fail_dma = true;
    assert(sd_open() && mhz == 25 && !adma && !low_voltage && !writes);
    sd_close();
    fail_dma = false;
    assert(sd_open() && mhz == 200 && adma);
    assert(!card_write(0, buffers[0], 2) && !writes);
    fail_write = true;
    assert(!card_write(PROJECT_LBA, buffers[0], 2));
    assert(writes == 1 && mhz == 25 && !adma && !low_voltage);
    sd_close();
    return 0;
}
