#pragma once

/* AM67 TRM SPRUJB3D, tables 5-4 and 5-22. Change only the raw-mode bit
 * across warm reset, preserving the oscillator and backup boot settings. */
#define PRIMARY_MASK (0xfU << 3)
#define MMCSD_BOOT   (8U << 3)
#define MMC1_PORT    (1U << 9)
#define RAW_MODE     (1U << 7)

static inline uint32_t devstat(void)
{
    return CSL_REG32_RD(CSL_WKUP_CTRL_MMR0_CFG0_BASE + CSL_WKUP_CTRL_MMR_CFG0_MAIN_DEVSTAT);
}

static inline bool mmc1Boot(uint32_t pins)
{
    return (pins & (PRIMARY_MASK | MMC1_PORT)) == (MMCSD_BOOT | MMC1_PORT);
}
