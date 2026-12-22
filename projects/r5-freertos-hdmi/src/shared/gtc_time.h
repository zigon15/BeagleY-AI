#pragma once

#include <stdint.h>
#include <drivers/soc.h>
#include <drivers/hw_include/cslr_gtc.h>
#include <drivers/hw_include/hw_types.h>

static inline uint32_t gtcFrequency(void)
{
    const uintptr_t base = CSL_WKUP_GTC0_GTC_CFG1_BASE;
    if (!(HW_RD_REG32(base + CSL_GTC_CFG1_CNTCR) & CSL_GTC_CFG1_CNTCR_EN_MASK))
        return 0;
    return HW_RD_REG32(base + CSL_GTC_CFG1_CNTFID0);
}

static inline uint32_t gtcLow(void)
{
    return HW_RD_REG32(CSL_WKUP_GTC0_GTC_CFG1_BASE + CSL_GTC_CFG1_CNTCV_LO);
}

static inline uint64_t gtcCount(void)
{
    /* Read the shared counter through 32-bit registers, retrying at rollover. */
    const uintptr_t base = CSL_WKUP_GTC0_GTC_CFG1_BASE;
    uint32_t hi, lo;
    do {
        hi = HW_RD_REG32(base + CSL_GTC_CFG1_CNTCV_HI);
        lo = HW_RD_REG32(base + CSL_GTC_CFG1_CNTCV_LO);
    } while (hi != HW_RD_REG32(base + CSL_GTC_CFG1_CNTCV_HI));
    return ((uint64_t)hi << 32) | lo;
}

static inline uint64_t gtcToUsec(uint64_t counts, uint32_t hz)
{
    /* Split before scaling so the intermediate can't overflow on long runs. */
    return counts / hz * 1000000U + counts % hz * 1000000U / hz;
}
