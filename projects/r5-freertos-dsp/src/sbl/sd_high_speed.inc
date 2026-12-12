
/* Compiled with the private SDK driver copy, for its command and PHY helpers.
 * MMC1 on BeagleY-AI: separate SD power (GPIO1_50) and I/O voltage (1_49).
 * The regulator GPIO, not SDHCI V1P8_SIGNAL_ENA, selects the I/O voltage. */
#include "ti_drivers_config.h"
#include "fat_extent.h"

static uint32_t sdCeiling;
static bool voltageSwitch;
static bool poweredDown;
static uint64_t powerOffUs;

void Sbl_sdBegin(uint32_t ceiling)
{
    sdCeiling = ceiling;
}

uint32_t Sbl_sdOcrArgument(MMCSD_Handle handle)
{
    MMCSD_Config *card = handle;
    const CSL_mmc_ctlcfgRegs *regs = (const CSL_mmc_ctlcfgRegs *)card->attrs->ctrlBaseAddr;
    uint32_t arg = (1U << 30) | (0x1ffU << 15);
    if (sdCeiling >= 100 && card->attrs->inputClkFreq == 200000000U &&
        (regs->CAPABILITIES & CSL_MMC_CTLCFG_CAPABILITIES_SDR50_SUPPORT_MASK))
        arg |= 1U << 24; /* S18R */
    return arg;
}

static bool dataLines(const CSL_mmc_ctlcfgRegs *regs, uint32_t expected, unsigned timeoutUs)
{
    uint64_t start = ClockP_getTimeUsec();
    do {
        if (((CSL_REG32_RD(&regs->PRESENTSTATE) >> 20) & 15U) == expected)
            return true;
    } while (ClockP_getTimeUsec() - start < timeoutUs);
    return false;
}

int32_t Sbl_sdVoltage(MMCSD_Handle handle)
{
    MMCSD_Config *card = handle;
    const CSL_mmc_ctlcfgRegs *regs = (const CSL_mmc_ctlcfgRegs *)card->attrs->ctrlBaseAddr;
    if (!(card->object->sdData->ocr & (1U << 24)))
        return SystemP_SUCCESS;
    if (!(Sbl_sdOcrArgument(handle) & (1U << 24)) || !card->object->isHC)
        return SystemP_FAILURE;

    MMCSD_Transaction cmd;
    MMCSD_initTransaction(&cmd);
    cmd.cmd = MMCSD_SD_CMD(11);
    voltageSwitch = true; /* Every failure after CMD11 needs a real power cycle. */
    if (MMCSD_transfer(handle, &cmd) != SystemP_SUCCESS || (cmd.response[0] & (1U << 19)) ||
        !dataLines(regs, 0, 1000))
        return SystemP_FAILURE;
    CSL_REG16_FINS(&regs->CLOCK_CONTROL, MMC_CTLCFG_CLOCK_CONTROL_SD_CLK_ENA, 0U);
    GPIO_pinWriteLow(SD_IO_3V3_BASE_ADDR, SD_IO_3V3_PIN);
    uint64_t start = ClockP_getTimeUsec();
    Sbl_prepareDsp();
    while (ClockP_getTimeUsec() - start < 5000U) {}
    CSL_REG16_FINS(&regs->CLOCK_CONTROL, MMC_CTLCFG_CLOCK_CONTROL_SD_CLK_ENA, 1U);
    if (!dataLines(regs, 15, 1000))
        return SystemP_FAILURE;
    card->object->isUHS = TRUE;
    return SystemP_SUCCESS;
}

/* Switching back to 3.3 V requires removing card power. Start the discharge
 * right after the last SD read, overlapping it with image authentication. */
bool Sbl_sdPowerDown(void)
{
    if (!voltageSwitch || poweredDown)
        return false;
    const CSL_mmc_ctlcfgRegs *regs = (const CSL_mmc_ctlcfgRegs *)CSL_MMCSD1_CTL_CFG_BASE;
    CSL_REG16_FINS(&regs->CLOCK_CONTROL, MMC_CTLCFG_CLOCK_CONTROL_SD_CLK_ENA, 0U);
    CSL_REG8_FINS(&regs->POWER_CONTROL, MMC_CTLCFG_POWER_CONTROL_SD_BUS_POWER, 0U);
    GPIO_pinWriteLow(SD_POWER_BASE_ADDR, SD_POWER_PIN);
    powerOffUs = ClockP_getTimeUsec();
    poweredDown = true;
    return true;
}

void Sbl_sdRestore(void)
{
    if (!voltageSwitch)
        return;
    Sbl_sdPowerDown();
    while (ClockP_getTimeUsec() - powerOffUs < 2000U) {}
    GPIO_pinWriteHigh(SD_IO_3V3_BASE_ADDR, SD_IO_3V3_PIN);
    ClockP_usleep(100);
    GPIO_pinWriteHigh(SD_POWER_BASE_ADDR, SD_POWER_PIN);
    voltageSwitch = false;
    poweredDown = false;
}

static void sdInputTap(const CSL_mmc_sscfgRegs *phy, unsigned tap)
{
    CSL_REG32_FINS(&phy->PHY_CTRL_4_REG, MMC_SSCFG_PHY_CTRL_4_REG_ITAPCHGWIN, 1U);
    CSL_REG32_FINS(&phy->PHY_CTRL_4_REG, MMC_SSCFG_PHY_CTRL_4_REG_ITAPDLYSEL, tap);
    CSL_REG32_FINS(&phy->PHY_CTRL_4_REG, MMC_SSCFG_PHY_CTRL_4_REG_ITAPDLYENA, 1U);
    CSL_REG32_FINS(&phy->PHY_CTRL_4_REG, MMC_SSCFG_PHY_CTRL_4_REG_ITAPCHGWIN, 0U);
}

/* A ROM handoff has no SDK card object or known RCA. Use bounded reads
 * which need neither CMD13 nor the driver's normal retries/reset sequence.
 * The same PIO path handles errors at the edges of the CMD19 tuning window. */
static void beginPio(uint32_t base, uint32_t command, uint32_t arg, unsigned size)
{
    const CSL_mmc_ctlcfgRegs *regs = (const CSL_mmc_ctlcfgRegs *)base;
    MMCSD_Transaction cmd;
    MMCSD_initTransaction(&cmd);
    cmd.cmd = command;
    cmd.arg = arg;
    cmd.dir = MMCSD_CMD_XFER_TYPE_READ;
    cmd.blockSize = size;
    const uint16_t ready = CSL_MMC_CTLCFG_NORMAL_INTR_STS_BUF_RD_READY_MASK;
    const uint16_t done = CSL_MMC_CTLCFG_NORMAL_INTR_STS_XFER_COMPLETE_MASK;
    MMCSD_halNormalIntrStatusClear(base, MMCSD_INTERRUPT_ALL_NORMAL);
    MMCSD_halErrorIntrStatusClear(base, MMCSD_INTERRUPT_ALL_ERROR);
    MMCSD_halNormalIntrStatusEnable(base, ready | done | CSL_MMC_CTLCFG_NORMAL_INTR_STS_CMD_COMPLETE_MASK);
    MMCSD_halErrorIntrStatusEnable(base, MMCSD_INTERRUPT_ALL_ERROR);
    CSL_REG16_WR(&regs->BLOCK_SIZE, size);
    CSL_REG16_WR(&regs->BLOCK_COUNT, 1);
    MMCSD_halSendCommand(base, &cmd);
}

static bool finishPio(uint32_t base, uint32_t *data, unsigned size, unsigned timeoutUs)
{
    const CSL_mmc_ctlcfgRegs *regs = (const CSL_mmc_ctlcfgRegs *)base;
    const uint16_t ready = CSL_MMC_CTLCFG_NORMAL_INTR_STS_BUF_RD_READY_MASK;
    const uint16_t done = CSL_MMC_CTLCFG_NORMAL_INTR_STS_XFER_COMPLETE_MASK;
    bool read = false;
    uint64_t start = ClockP_getTimeUsec();
    do {
        uint16_t status = CSL_REG16_RD(&regs->NORMAL_INTR_STS);
        if (CSL_REG16_RD(&regs->ERROR_INTR_STS))
            break;
        if (!read && (status & ready)) {
            MMCSD_halNormalIntrStatusClear(base, ready);
            for (unsigned i = 0; i < size / 4; ++i)
                data[i] = CSL_REG32_RD(&regs->DATA_PORT);
            read = true;
        }
        if (read && (status & done))
            return true;
    } while (ClockP_getTimeUsec() - start < timeoutUs);
    MMCSD_halLinesResetCmd(base);
    MMCSD_halLinesResetDat(base);
    return false;
}

static bool sdTuneBlock(uint32_t base)
{
    static const uint8_t pattern[64] = {
        0xff,0x0f,0xff,0x00,0xff,0xcc,0xc3,0xcc,0xc3,0x3c,0xcc,0xff,0xfe,0xff,0xfe,0xef,
        0xff,0xdf,0xff,0xdd,0xff,0xfb,0xff,0xfb,0xbf,0xff,0x7f,0xff,0x77,0xf7,0xbd,0xef,
        0xff,0xf0,0xff,0xf0,0x0f,0xfc,0xcc,0x3c,0xcc,0x33,0xcc,0xcf,0xff,0xef,0xff,0xee,
        0xff,0xfd,0xff,0xfd,0xdf,0xff,0xbf,0xff,0xbb,0xff,0xf7,0xff,0xf7,0x7f,0x7b,0xde,
    };
    uint32_t data[16];
    beginPio(base, MMCSD_SD_CMD(19), 0, sizeof(data));
    return finishPio(base, data, sizeof(data), 250) && !memcmp(data, pattern, sizeof(data));
}

static bool sdTune(const MMCSD_Attrs *attrs, uint32_t *selected)
{
    const CSL_mmc_sscfgRegs *phy = (const CSL_mmc_sscfgRegs *)attrs->ssBaseAddr;
    unsigned best = 0, run = 0;
    /* J722S MMC1 uses a linear (non-DLL) delay line. */
    for (unsigned tap = 0; tap < 32; ++tap) {
        sdInputTap(phy, tap);
        run = sdTuneBlock(attrs->ctrlBaseAddr) ? run + 1 : 0;
        if (run > best) {
            best = run;
            *selected = tap - (run - 1) / 2;
        }
    }
    if (best < 3)
        return false;
    sdInputTap(phy, *selected);
    return sdTuneBlock(attrs->ctrlBaseAddr);
}

static bool highSpeedCapable(const MMCSD_Attrs *attrs)
{
    const CSL_mmc_ctlcfgRegs *regs = (const CSL_mmc_ctlcfgRegs *)attrs->ctrlBaseAddr;
    return (attrs->supportedModes & MMCSD_SUPPORT_SD_HS) &&
           (regs->CAPABILITIES & CSL_MMC_CTLCFG_CAPABILITIES_HIGH_SPEED_SUPPORT_MASK);
}

/* CMD6 group 1: query the common modes, then check the switch response.
 * On the ROM path both commands run across DDR initialization steps. */
static void querySpeed(uint32_t base)
{
    beginPio(base, MMCSD_SD_CMD(6), 0x00fffff1U, 64);
}

static bool supported(const uint8_t *data, unsigned mode)
{
    return (data[13] & (1U << mode)) && !(data[17] && (data[29] & (1U << mode)));
}

static unsigned switchSpeed(const MMCSD_Attrs *attrs, unsigned timeoutUs)
{
    uint32_t words[16];
    const uint8_t *data = (const uint8_t *)words;
    if (!finishPio(attrs->ctrlBaseAddr, words, sizeof(words), timeoutUs))
        return 0;
    unsigned mode = 1;
    if (voltageSwitch) {
        const CSL_mmc_ctlcfgRegs *regs = (const CSL_mmc_ctlcfgRegs *)attrs->ctrlBaseAddr;
        mode = 2;
        if (sdCeiling == 200 && (data[13] & 8U) &&
            (regs->CAPABILITIES & CSL_MMC_CTLCFG_CAPABILITIES_SDR104_SUPPORT_MASK))
            mode = 3;
    }
    if (!supported(data, mode))
        return 0;
    beginPio(attrs->ctrlBaseAddr, MMCSD_SD_CMD(6), 0x80fffff0U | mode, 64);
    return mode;
}

static uint32_t finishSpeed(const MMCSD_Attrs *attrs, unsigned mode, uint32_t *tap, unsigned timeoutUs)
{
    const CSL_mmc_ctlcfgRegs *regs = (const CSL_mmc_ctlcfgRegs *)attrs->ctrlBaseAddr;
    const CSL_mmc_sscfgRegs *phy = (const CSL_mmc_sscfgRegs *)attrs->ssBaseAddr;
    uint32_t words[16];
    const uint8_t *data = (const uint8_t *)words;
    if (!mode || !finishPio(attrs->ctrlBaseAddr, words, sizeof(words), timeoutUs) ||
        !supported(data, mode) || (data[16] & 15U) != mode)
        return 0;

    const unsigned mhz = 25U << mode;
    CSL_REG16_FINS(&regs->CLOCK_CONTROL, MMC_CTLCFG_CLOCK_CONTROL_SD_CLK_ENA, 0U);
    CSL_REG8_FINS(&regs->HOST_CONTROL1, MMC_CTLCFG_HOST_CONTROL1_HIGH_SPEED_ENA, 1U);
    /* OTAP and clock buffer values from the J722S MMC1 device tree. */
    CSL_REG32_FINS(&phy->PHY_CTRL_4_REG, MMC_SSCFG_PHY_CTRL_4_REG_OTAPDLYENA, 1U);
    CSL_REG32_FINS(&phy->PHY_CTRL_4_REG, MMC_SSCFG_PHY_CTRL_4_REG_OTAPDLYSEL,
                   mode == 3 ? 6U : mode == 2 ? 12U : 0U);
    sdInputTap(phy, 0);
    if (voltageSwitch) {
        CSL_REG16_FINS(&regs->HOST_CONTROL2, MMC_CTLCFG_HOST_CONTROL2_UHS_MODE_SELECT, mode);
        CSL_REG32_FINS(&phy->PHY_CTRL_5_REG, MMC_SSCFG_PHY_CTRL_5_REG_CLKBUFSEL, 7U);
    }
    if (MMCSD_halSetBusFreq(attrs->ctrlBaseAddr, attrs->inputClkFreq, mhz * 1000000U, 0U) != SystemP_SUCCESS ||
        !CSL_REG16_FEXT(&regs->CLOCK_CONTROL, MMC_CTLCFG_CLOCK_CONTROL_SD_CLK_ENA) ||
        CSL_REG16_FEXT(&regs->CLOCK_CONTROL, MMC_CTLCFG_CLOCK_CONTROL_SDCLK_FRQSEL) != (mhz == 200 ? 0U : 100U / mhz) ||
        CSL_REG16_FEXT(&regs->CLOCK_CONTROL, MMC_CTLCFG_CLOCK_CONTROL_SDCLK_FRQSEL_UPBITS))
        return 0;
    if (voltageSwitch && !sdTune(attrs, tap))
        return 0;
    return mhz;
}

uint32_t Sbl_sdSelect(MMCSD_Handle handle, uint32_t *tap)
{
    MMCSD_Config *card = handle;
    if (sdCeiling == 25 || !card->object->sdData->specVersion || !highSpeedCapable(card->attrs))
        return voltageSwitch ? 0 : 25;
    querySpeed(card->attrs->ctrlBaseAddr);
    unsigned mode = switchSpeed(card->attrs, 100000);
    return finishSpeed(card->attrs, mode, tap, 100000);
}

static bool romSector(uint32_t lba, uint32_t *data)
{
    const uint32_t base = CSL_MMCSD1_CTL_CFG_BASE;
    beginPio(base, MMCSD_MMC_CMD(17), lba, 512);
    return finishPio(base, data, 512, 3000);
}

bool Sbl_sdProbeRom(void)
{
    MMCSD_Config *card = &gMmcsdConfig[CONFIG_MMCSD0];
    const uint32_t base = card->attrs->ctrlBaseAddr;
    const CSL_mmc_ctlcfgRegs *regs = (const CSL_mmc_ctlcfgRegs *)base;
    /* J722S ROM leaves MMC1 selected: 4-bit, 3.3 V, 200 MHz / 8,
     * last single-block read returned READY_FOR_DATA in transfer state. */
    if (!highSpeedCapable(card->attrs) || card->attrs->inputClkFreq != 200000000U ||
        regs->HOST_CONTROL1 != 2 || regs->POWER_CONTROL != 15 || regs->CLOCK_CONTROL != 0x407 ||
        (regs->PRESENTSTATE & 0x00f00007U) != 0x00f00000U ||
        (regs->COMMAND >> 8) != 17 || regs->RESPONSE[0] != 0x900 || regs->ERROR_INTR_STS)
        return false;
    querySpeed(base);
    return true;
}

bool Sbl_sdSwitchRom(void)
{
    return switchSpeed(gMmcsdConfig[CONFIG_MMCSD0].attrs, 4000) == 1;
}

bool Sbl_sdPrefetch(uint8_t *buffer, uint32_t capacity, uint32_t *bytes)
{
    MMCSD_Config *card = &gMmcsdConfig[CONFIG_MMCSD0];
    const uint32_t base = card->attrs->ctrlBaseAddr;
    uint32_t lba, tap;
    if (finishSpeed(card->attrs, 1, &tap, 3000) != 50 || !appExtent(romSector, capacity, &lba, bytes))
        return false;

    MMCSD_Transaction read;
    MMCSD_initTransaction(&read);
    read.cmd = MMCSD_MMC_CMD(18);
    read.arg = lba;
    read.dir = MMCSD_CMD_XFER_TYPE_READ;
    read.blockCount = (*bytes + 511) / 512;
    read.dataBuf = buffer;
    read.autoCmdEn = 1; /* Auto CMD12, no RCA needed */
    read.enableDma = 1;
    MMCSD_halNormalIntrStatusClear(base, MMCSD_INTERRUPT_ALL_NORMAL);
    MMCSD_halErrorIntrStatusClear(base, MMCSD_INTERRUPT_ALL_ERROR);
    CacheP_wbInv(buffer, read.blockCount * 512, CacheP_TYPE_ALLD);
    if (MMCSD_setupADMA2(card, gADMA2Desc, &read, read.blockCount * 512) != SystemP_SUCCESS)
        return false;
    MMCSD_halSendCommand(base, &read);
    return true;
}

bool Sbl_sdFinish(void)
{
    const uint32_t base = CSL_MMCSD1_CTL_CFG_BASE;
    const CSL_mmc_ctlcfgRegs *regs = (const CSL_mmc_ctlcfgRegs *)base;
    uint64_t start = ClockP_getTimeUsec();
    const uint16_t done = CSL_MMC_CTLCFG_NORMAL_INTR_STS_XFER_COMPLETE_MASK |
                          CSL_MMC_CTLCFG_NORMAL_INTR_STS_CMD_COMPLETE_MASK;
    do {
        uint16_t status = regs->NORMAL_INTR_STS;
        if (regs->ERROR_INTR_STS)
            break;
        if ((status & done) == done && !(regs->PRESENTSTATE & 7U))
            return true;
    } while (ClockP_getTimeUsec() - start < 10000U);
    return false;
}

void Sbl_sdAbortRom(void)
{
    /* A failed CMD18 may leave the card sending data even if the host has
     * reset its data line. Stop ADMA, then give CMD0 a fresh 3.3 V card. */
    MMCSD_halSoftReset(CSL_MMCSD1_CTL_CFG_BASE);
    GPIO_pinWriteLow(SD_POWER_BASE_ADDR, SD_POWER_PIN);
    ClockP_usleep(2000);
    GPIO_pinWriteHigh(SD_POWER_BASE_ADDR, SD_POWER_PIN);
    ClockP_usleep(5000);
}
