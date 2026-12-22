
#include "fat_extent.h"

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
