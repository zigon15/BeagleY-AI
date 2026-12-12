
/* Compiled with the private SDK driver copy, for its command and PHY helpers.
 * MMC1 on BeagleY-AI: separate SD power (GPIO1_50) and I/O voltage (1_49).
 * The regulator GPIO, not SDHCI V1P8_SIGNAL_ENA, selects the I/O voltage. */
#include "ti_drivers_config.h"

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

/* Manual tuning: errors are expected at the edges of the sampling window.
 * Use bounded single-block PIO, without the driver's normal retries/CMD12. */
static bool sdTuneBlock(uint32_t base)
{
    static const uint8_t pattern[64] = {
        0xff,0x0f,0xff,0x00,0xff,0xcc,0xc3,0xcc,0xc3,0x3c,0xcc,0xff,0xfe,0xff,0xfe,0xef,
        0xff,0xdf,0xff,0xdd,0xff,0xfb,0xff,0xfb,0xbf,0xff,0x7f,0xff,0x77,0xf7,0xbd,0xef,
        0xff,0xf0,0xff,0xf0,0x0f,0xfc,0xcc,0x3c,0xcc,0x33,0xcc,0xcf,0xff,0xef,0xff,0xee,
        0xff,0xfd,0xff,0xfd,0xdf,0xff,0xbf,0xff,0xbb,0xff,0xf7,0xff,0xf7,0x7f,0x7b,0xde,
    };
    const CSL_mmc_ctlcfgRegs *regs = (const CSL_mmc_ctlcfgRegs *)base;
    uint32_t data[16];
    MMCSD_Transaction cmd;
    MMCSD_initTransaction(&cmd);
    cmd.cmd = MMCSD_SD_CMD(19);
    cmd.dir = MMCSD_CMD_XFER_TYPE_READ;
    cmd.blockSize = sizeof(data);
    const uint16_t ready = CSL_MMC_CTLCFG_NORMAL_INTR_STS_BUF_RD_READY_MASK;
    const uint16_t done = CSL_MMC_CTLCFG_NORMAL_INTR_STS_XFER_COMPLETE_MASK;
    MMCSD_halNormalIntrStatusClear(base, MMCSD_INTERRUPT_ALL_NORMAL);
    MMCSD_halErrorIntrStatusClear(base, MMCSD_INTERRUPT_ALL_ERROR);
    MMCSD_halNormalIntrStatusEnable(base, ready | done | CSL_MMC_CTLCFG_NORMAL_INTR_STS_CMD_COMPLETE_MASK);
    MMCSD_halErrorIntrStatusEnable(base, MMCSD_INTERRUPT_ALL_ERROR);
    CSL_REG16_WR(&regs->BLOCK_SIZE, sizeof(data));
    CSL_REG16_WR(&regs->BLOCK_COUNT, 1);
    MMCSD_halSendCommand(base, &cmd);
    bool read = false;
    uint64_t start = ClockP_getTimeUsec();
    do {
        uint16_t status = CSL_REG16_RD(&regs->NORMAL_INTR_STS);
        if (CSL_REG16_RD(&regs->ERROR_INTR_STS))
            break;
        if (!read && (status & ready)) {
            MMCSD_halNormalIntrStatusClear(base, ready);
            for (unsigned i = 0; i < 16; ++i)
                data[i] = CSL_REG32_RD(&regs->DATA_PORT);
            read = true;
        }
        if (read && (status & done))
            return !memcmp(data, pattern, sizeof(data));
    } while (ClockP_getTimeUsec() - start < 250);
    MMCSD_halLinesResetCmd(base);
    MMCSD_halLinesResetDat(base);
    return false;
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

uint32_t Sbl_sdSelect(MMCSD_Handle handle, uint32_t *tap)
{
    MMCSD_Config *card = handle;
    const MMCSD_Attrs *attrs = card->attrs;
    const CSL_mmc_ctlcfgRegs *regs = (const CSL_mmc_ctlcfgRegs *)attrs->ctrlBaseAddr;
    const CSL_mmc_sscfgRegs *phy = (const CSL_mmc_sscfgRegs *)attrs->ssBaseAddr;
    uint8_t *data = card->object->tempDataBuf;
    if (sdCeiling == 25 || !card->object->sdData->specVersion ||
        !(attrs->supportedModes & MMCSD_SUPPORT_SD_HS) ||
        !(regs->CAPABILITIES & CSL_MMC_CTLCFG_CAPABILITIES_HIGH_SPEED_SUPPORT_MASK))
        return voltageSwitch ? 0 : 25;

    /* SD CMD6 group 1: query at the identification rate, then select the
     * fastest mode shared by the card, the controller and the board. */
    unsigned mode = 1;
    for (unsigned change = 0; change <= 1; ++change) {
        MMCSD_Transaction cmd;
        MMCSD_initTransaction(&cmd);
        cmd.cmd = MMCSD_SD_CMD(6);
        cmd.arg = (change << 31) | 0x00fffff0U | mode;
        cmd.dir = MMCSD_CMD_XFER_TYPE_READ;
        cmd.blockSize = 64;
        cmd.dataBuf = data;
        memset(data, 0, 64);
        if (MMCSD_transfer(handle, &cmd) != SystemP_SUCCESS)
            return 0;
        if (!change && voltageSwitch) {
            mode = 2;
            if (sdCeiling == 200 && (data[13] & 8U) &&
                (regs->CAPABILITIES & CSL_MMC_CTLCFG_CAPABILITIES_SDR104_SUPPORT_MASK))
                mode = 3;
        }
        if (!(data[13] & (1U << mode)) || (data[17] && (data[29] & (1U << mode))) ||
            (change && (data[16] & 15U) != mode))
            return 0;
    }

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
