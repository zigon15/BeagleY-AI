#pragma once

#include "sa3ul.h"

/* Firmware session policy. No hardware access during local recovery or
 * cached boots. Initialization failure is recoverable before DMA starts. */
bool accelerator_open(void);
void accelerator_close(void);
void accelerator_toggle(void);
void accelerator_validate(bool large);
bool accelerate_window(uint32_t bytes);
bool window_digest(uint8_t *data, uint32_t bytes, uint8_t digest[32]);
bool window_digest_to(uint8_t *data, uint8_t *scratch, uint32_t bytes, uint8_t digest[32]);
bool accelerate_readback(uint64_t bytes);
#ifdef NETBOOT_RTOS
bool readback_whole(uint64_t bytes);
bool readback_digest(uint32_t bytes, uint8_t digest[32]);
#endif
bool readback_submit(uint8_t *data, uint64_t total, uint32_t bytes, bool first);
bool readback_collect(uint8_t digest[32]);
void readback_disable(void);
