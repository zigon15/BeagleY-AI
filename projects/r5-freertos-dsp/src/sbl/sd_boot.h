#pragma once

#include <stdbool.h>
#include <drivers/mmcsd.h>
#include "sd_speed.h"

void Sbl_trainDDR(void);
void Sbl_prepareDsp(void);
bool Sbl_sdProbeRom(void);
bool Sbl_sdSwitchRom(void);
bool Sbl_sdPrefetch(uint8_t *buffer, uint32_t capacity, uint32_t *bytes);
bool Sbl_sdFinish(void);
void Sbl_sdAbortRom(void);
uint32_t Sbl_sdOcrArgument(MMCSD_Handle handle);
int32_t Sbl_sdVoltage(MMCSD_Handle handle);
uint32_t Sbl_sdSelect(MMCSD_Handle handle, uint32_t *tap);
void Sbl_sdBegin(uint32_t ceiling);
bool Sbl_sdPowerDown(void);
void Sbl_sdRestore(void);
