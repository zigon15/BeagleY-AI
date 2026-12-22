#pragma once

#include <stdbool.h>
#include <drivers/mmcsd.h>

/* Select the ceiling before MMCSD_open: ACMD41 must request 1.8 V for UHS.
 * Close and restore even on a failed open, since CMD11 may have started. */
void Sbl_sdBegin(uint32_t ceiling);
uint32_t Sbl_sdOcrArgument(MMCSD_Handle handle);
int32_t Sbl_sdVoltage(MMCSD_Handle handle, void (*duringSwitch)(void));
uint32_t Sbl_sdSelect(MMCSD_Handle handle, uint32_t *tap);
bool Sbl_sdPowerDown(void);
void Sbl_sdRestore(void);
