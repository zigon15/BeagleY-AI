#pragma once

#include "packet.h"

/* Placement tests reserve the RX tail for contexts until reset. */
typedef union {
    uint64_t ecc[CAPACITY / sizeof(uint64_t)];
    struct {
        uint8_t payload[SHORT_RX];
        Context sc[MCU_CONTEXTS];
    } split;
} RxBank;
_Static_assert(sizeof(RxBank) == CAPACITY && offsetof(RxBank, split.sc) % 128 == 0,
               "MCU contexts cannot share cache lines with RX");
extern RxBank rxBank;
extern uint8_t *const input;
extern uint8_t *const output;

uint64_t nowUs(void);
bool cancelled(void);
void print(const char *format, ...);
void resetToManager(void);
void consoleInput(uint8_t ch);
void executeCommand(const char *command);
bool fragmentTests(void);
extern StreamMode streamMode;

static inline bool managerPins(uint32_t pins, uint32_t *next)
{
    const uint32_t primary = 15U << 3, mmc = 8U << 3, mmc1 = 1U << 9, raw = 1U << 7;
    if ((pins & (primary | mmc1 | raw)) != (mmc | mmc1 | raw))
        return false;
    *next = pins & ~raw;
    return true;
}
