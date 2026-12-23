#pragma once
#include <stddef.h>
#include "cpu_load.h"
#include "sample_config.h"

enum { PLATFORM_ABI = 0x534d0001 };
typedef struct {
    volatile uint32_t abi, services, state, request, done, count, errors, lastUs;
    volatile uint32_t benchUs, matches, signature, reportRequest;
    volatile uint32_t reportReady;
    char report[1280];
    struct { volatile uint32_t reportReady; char report[1280]; } ai;
} SampleMailbox;
_Static_assert(offsetof(SampleMailbox,ai) == 1332 && sizeof(SampleMailbox) <= 65536, "sample IPC ABI");
#define MAILBOX ((SampleMailbox *)0xb0000000U)
static inline void barrier(void) { sharedFence(); }
static inline bool monitorFeedEnabled(void) { return false; }
bool startMonitor(void);
void monitorWake(void);
void yieldToMonitor(void);
void reportMonitors(void);
void sampleStart(void);
void sampleWorker(void);
