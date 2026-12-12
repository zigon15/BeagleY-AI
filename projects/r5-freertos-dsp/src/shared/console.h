#pragma once

#include <stdint.h>

/* One independent ring in each R5 image; only the UART owner may use it. */
void consoleInit(void);
void consolePutChar(char ch);
void consoleTxRefill(uint32_t base);
void consoleFlush(void);
uint32_t consoleBlockedUs(void);
