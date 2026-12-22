#pragma once

#include <stdbool.h>
#include <stdint.h>

enum { CAPACITY = 128 * 1024, DIGEST = 32 };

/* Both buffers remain owned by DMA between start and completion. A failed
 * transfer quarantines them until a reset if there may be outstanding I/O. */
extern uint8_t *const input;
extern uint8_t *const output;
typedef enum {
    REG_UNREAD, REG_OK, REG_ABORT, REG_ALL_ONES, REG_RESERVED
} ReadState;
typedef struct {
    uint32_t value, fault;
    ReadState state;
} RegisterRead;

typedef struct {
    const char *stage;
    int32_t rc;
    uint32_t engines, tx, rx;
    RegisterRead txCred, rxCred, cacheCtrl, cacheMiss, cacheId;
    uint32_t attributes;
    unsigned assigned, queried;
    uint64_t packets, bytes, digests, reuses, rejected;
    int32_t defaultRxRc;
    bool ready, retry, quarantined, mcuReserved;
} Accelerator;
extern Accelerator hw;
bool probe(void);
bool startHash(uint64_t total, uint32_t bytes);
bool continueHash(uint32_t bytes);
bool finishPacket(uint8_t digest[DIGEST]);
void stopAccelerator(void);

uint64_t nowUs(void);
bool cancelled(void);
void print(const char *format, ...);
void resetToManager(void);
void consoleInput(uint8_t ch);
void executeCommand(const char *command);

static inline bool managerPins(uint32_t pins, uint32_t *next)
{
    const uint32_t primary = 15U << 3, mmc = 8U << 3, mmc1 = 1U << 9, raw = 1U << 7;
    if ((pins & (primary | mmc1 | raw)) != (mmc | mmc1 | raw))
        return false;
    *next = pins & ~raw;
    return true;
}
