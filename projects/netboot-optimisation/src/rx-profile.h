#pragma once
#include <stdbool.h>
#include <stdint.h>

typedef enum {
    RX_CONTROL, RX_RING_IO, RX_INVALIDATE, RX_PARSE, RX_CHECKSUM,
    RX_PROTOCOL, RX_PROOF, RX_COPY, RX_STAGES
} RxStage;

extern volatile bool rxTracing;
void rxProfileReset(bool enable);
void rxBegin(const void *worker);
void rxMark(RxStage next);
void rxEnd(void);
uint64_t rxCycles(RxStage stage);
void rxProfileReport(unsigned packets);
#define RX_STAGE(s) do { if (rxTracing) rxMark(s); } while (0)

#include "rx-experiments.h"
