#pragma once

#include "gfx.h"
#include "profile.h"
#include "camera_controls.h"
#include "cpu_load.h"

/* SBL clears the mailbox before releasing MCU. Both R5F applications map
 * this 64 KiB range as normal non-cacheable memory. */
enum DisplayState {
    BOOTING, STARTING, SCANOUT, RUNNING, CLOCK_ERROR, DSS_ERROR,
    I2C_ERROR, BRIDGE_ERROR, VIDEO_ERROR, COMMAND_ERROR, FLIP_ERROR, MCU_ERROR
};

enum { PIXEL_HZ = 148500000, MAX_CLOCK_STEPS = 28, NO_CLOCK = 0xffff };

typedef struct {
    char operation[28];
    uint16_t device, clock;
    uint32_t value;
    int32_t status;
    bool valid;
} ClockStep;

typedef struct {
    ClockStep step[MAX_CLOCK_STEPS];
    uint32_t count, pixelHz, sysStatus;
    bool pixelRead, resetRead;
} ClockReport;

enum VissStage { VISS_SUBMIT = 24, VISS_WAIT, VISS_DEQUEUE, VISS_EVENT };
typedef struct {
    uint32_t stage, elapsedUs, cfaMode, cfaRegister, dpc, control;
    uint32_t rawStatus, noiseStatus, topStatus, lseError, lseIdle;
} VissFailure;

typedef struct {
    volatile uint32_t request, done, action, state, sensor, captured, errors, skipped;
    volatile uint32_t shown, latencyUs, fps10, stage, code, value, ispUs;
    volatile uint32_t drops, overflows, crc, ecc, ispErrors;
    volatile uint32_t yBitsBefore, yBitsAfter, colorConfig;
    volatile CameraSettings settings;
    volatile CameraReading reading;
    volatile uint32_t samples, meterErrors, bars;
    volatile uint32_t fitPhase, fitMs, fitFrames;
    volatile uint32_t dpcActive, dpcCount, noiseLevel;
    /* Alternate sums so WKUP can sample a complete count/time pair. */
    volatile uint32_t ispFrames, ispTotalUs[2];
    /* A failed job retains its DMA loans until reset. Keep the evidence
     * across stop(), which clears the active filter state. */
    VissFailure failure;
} CameraReport;
enum CameraState { CAMERA_IDLE, CAMERA_PROBED, CAMERA_STARTING, CAMERA_LIVE, CAMERA_PATTERN, CAMERA_FAILED };
enum Scene { PLOTS, IMAGES, PREVIEW, DASHBOARD, RAW_VIEW, RGB_BARS };

typedef struct {
    volatile uint32_t request, done;
    uint32_t attributes, base, uv, size, fir[4], center[2], side[2], csc[8];
    uint32_t vsync, generation;
} VideoReport;

typedef struct {
    volatile uint32_t services, state, submitted, consumed, startedBatch;
    volatile uint32_t mode, rendered, presented, discarded, repeated;
    volatile uint32_t retired; /* one credit per confirmed swap or mailbox discard */
    /* WKUP owns request, MCU publishes the completed report with done. */
    volatile uint32_t initRequest, initDone;
    ClockReport clocks;
    volatile uint32_t bridgeId, bridgeStatus, underflows;
    volatile uint32_t vsyncs, renderUs, queueUs;
    volatile uint32_t profileRequest, profileDone, measurement;
    Profile profile;
    uint32_t submitTime[BATCH_SLOTS];
    FrameSample sample[BATCH_SLOTS];
    volatile uint32_t reportRequest, reportReady;
    char report[1280];
    FrameStore frames;
    CameraReport camera;
    volatile uint32_t scene;
    VideoReport video;
    CpuFeed cpu[CPU_CORES];
} Mailbox;

_Static_assert(sizeof(Mailbox) <= 65536, "IPC MPU region overflow");
#define MAILBOX ((Mailbox *)0xb0000000U)
static inline void barrier(void) { __asm__ volatile ("dmb sy" ::: "memory"); }

/* The next 64 KiB is cacheable DDR on both R5Fs. Keep each payload on
 * separate cache lines, with all ownership counters in MAILBOX.
 * WKUP is the sole writer. MCU only reads between submitted and consumed. */
typedef struct { Batch data; } __attribute__((aligned(128))) CachedSlot;
_Static_assert(sizeof(CachedSlot)*BATCH_SLOTS <= 65536, "cached batch area overflow");
static inline Batch *payloadSlot(unsigned slot)
{
    CachedSlot *cached = (CachedSlot *)0xb0010000U;
    return &cached[slot].data;
}
