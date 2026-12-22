#pragma once
#include <stdint.h>

enum { RX_OVERRUN = 1, RX_LINE_ERROR = 2, RX_OVERFLOW = 4 };
void consoleStart(uint32_t base);
int consoleKey(unsigned ms);
void consoleDrain(void);
void consoleInput(uint8_t ch);
void consoleFault(unsigned fault);
#ifdef HOST_UART
void consoleReceive(uint8_t ch, unsigned fault);
#endif
