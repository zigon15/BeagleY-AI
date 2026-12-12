#ifndef R5_DSP_MAILBOX_H
#define R5_DSP_MAILBOX_H

#include <stdint.h>

/* Reserved by this project's memory map; non-cacheable on both application cores. */
#define MAILBOX_ADDRESS 0xb0000000u
#define VECTOR_LENGTH 16u
enum { IDLE, REQUEST, COMPLETE, DSP_READY };

/* The SBL starts WKUP_TIMER0 before DDR, then pairs it with the GTC.
 * After initUs all milestones are raw GTC counts, shared by WKUP and C75. */
struct boot_timing {
    uint32_t uartStartUs, uartReadyUs;
    uint32_t dmaStartUs, dmaReadyUs, initUs;
    uint32_t gtcHz, sdMHz, blockedUs, imageBytes;
    uint64_t initCount, ddrStart, ddrDone, ddrCheck, sdOpen, sdReady, dmaOpen, mountStart, mounted, fileOpen;
    uint64_t readStart, readEnd, parseStart, authenticated, parsed;
    uint64_t prepareStart, requested, clocked, powered, ramReady, copyStart, dspLoaded, dmLoaded;
    uint64_t launchCount, cacheDone, dspReleased, sdRestored, flushStart, flushed, handoff;
    uint32_t ddrHz, sdWidth, sdDma, sdTap;
    uint32_t romRead;
};

/* Separate cache lines: WKUP writes the final handoff after C75 has started.
 * C75 and the WKUP application use a noncacheable mapping of the entire page. */
#define BOOT_TIMING ((volatile struct boot_timing *)(uintptr_t)(MAILBOX_ADDRESS + 512U))

struct mailbox {
    uint32_t state;
    uint32_t vector[VECTOR_LENGTH];
    uint32_t sum;
    uint64_t dspEntry, dspRequest, sumStart, sumEnd, publish;
    uint32_t dspNotify, dspMmu, dspL1d;
    uint32_t dspClockChecked, dspTicklessHz;
    uint32_t dspIdleEntries, dspTimerWakes, dspOtherWakes, dspSuppressed;
    uint32_t dspReady;
};

#define MAILBOX ((volatile struct mailbox *)(uintptr_t)MAILBOX_ADDRESS)

#endif
