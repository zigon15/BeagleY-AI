#pragma once

#include <stdint.h>

uint32_t sd_open(void);
void sd_close(void);
void sd_info(void);
void sd_toggle_speed(void);
void sd_toggle_dma(void);
void sd_benchmark(void);
