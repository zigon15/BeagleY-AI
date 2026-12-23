#pragma once

#include <stdbool.h>
#include <stdint.h>

/* CPPI5 DESCINFO.PKTLEN occupies bits 21:0. The command label's extended
 * authentication length does not extend the DMA packet length. */
enum { CAPACITY = 128 * 1024, DIGEST = 32, SA3UL_PACKET_MAX = 0x3fffff };
/* The interrupt aggregator indexes RX completions by flow. */
enum { SA3UL_RX_FLOW = 35 };

typedef enum {
    REG_UNREAD, REG_OK, REG_ABORT, REG_ALL_ONES, REG_RESERVED
} ReadState;
typedef struct {
    uint32_t value, fault;
    ReadState state;
} RegisterRead;

typedef struct {
    const char *stage;
    uint8_t *source, *destination;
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
/* Bind aligned, DMA-accessible memory before submission. Keep it reserved
 * through completion, or until reset on quarantine. */
bool bindBuffers(uint8_t *source, uint8_t *destination);
/* Explicit extent for larger DDR buffers. Both buffers must cover bytes. */
bool bindBuffersSized(uint8_t *source, uint8_t *destination, uint32_t bytes);
bool probe(void);
bool startHash(uint64_t total, uint32_t bytes);
bool continueHash(uint32_t bytes);
bool finishPacket(uint8_t digest[DIGEST]);
void stopAccelerator(void);
void closeAccelerator(void);
bool shaProbeAbort(uint32_t address, uint32_t status, uint32_t write, uint32_t spsr);

typedef enum {
    STREAM_TI, STREAM_FRAGMENT, STREAM_CONTEXT_LENGTH, STREAM_NO_TRAILER, STREAM_FIRST_LENGTH,
    STREAM_COUNT
} StreamMode;
bool startStream(uint64_t total, uint32_t bytes, StreamMode mode);
const char *streamName(StreamMode mode);
void abandonStream(void);
