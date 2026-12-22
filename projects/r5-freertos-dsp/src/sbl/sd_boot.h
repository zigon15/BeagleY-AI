#pragma once

#include "sd_high_speed.h"
#include "sd_speed.h"

void Sbl_trainDDR(void);
void Sbl_prepareDsp(void);
bool Sbl_sdProbeRom(void);
bool Sbl_sdSwitchRom(void);
bool Sbl_sdPrefetch(uint8_t *buffer, uint32_t capacity, uint32_t *bytes);
bool Sbl_sdFinish(void);
void Sbl_sdAbortRom(void);
