#pragma once

#include <stdbool.h>
#include <stdint.h>

/* AM67 TRM SPRUJB3D, tables 5-4 and 5-22. The Boot Manager selects
 * raw MMC1 before launching the project. Preserve all other boot pins. */
static inline bool bootManagerPins(uint32_t pins, uint32_t *filesystem)
{
    const uint32_t primary = 0xfU << 3, mmcsd = 8U << 3;
    const uint32_t mmc1 = 1U << 9, raw = 1U << 7;
    if ((pins & (primary | mmc1 | raw)) != (mmcsd | mmc1 | raw))
        return false;
    *filesystem = pins & ~raw;
    return true;
}
