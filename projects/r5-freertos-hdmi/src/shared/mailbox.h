#pragma once

#include <stddef.h>
#include "gfx.h"
#include "profile.h"
#include "camera.h"
#include "display.h"
#include "bcdma.h"
#include "cpu_load.h"
#include "vision.h"
#include "submission.h"

enum Scene { PLOTS, IMAGES, PREVIEW, DASHBOARD, RAW_VIEW, RGB_BARS };
enum { AI_IMAGE = PROCESSED_IMAGE };

/* SBL clears the mailbox before releasing MCU and C75. All three cores map
 * this 64 KiB range as normal non-cacheable memory. */
enum { DMA_SIZES = 7, PLATFORM_ABI = 0x48440007 };
static const uint32_t transferSizes[DMA_SIZES] = {64,256,1024,4096,65536,1048576,8294400};
typedef struct {
    volatile uint32_t policy, request, done, sequence;
    BcdmaProfile profile;
    DmaStats stats;
    uint32_t reused, pending, threshold, cpuUs[DMA_SIZES], dmaUs[DMA_SIZES], verified;
} TransferChannel;

typedef struct {
    YoloOverlay overlay[FRAME_SLOTS];
    VisionControls vision;
    VisionResult results[FRAME_SLOTS];
    volatile uint32_t boxPercent;
} ResultChannel;

typedef struct {
    /* C75 accesses only this fixed-width prefix. No pointers or enums. */
    FrameStore frames;
    AiReport ai;
    volatile uint32_t scene, reportRequest;
    ResultChannel result;
    volatile uint32_t abi;
    volatile uint32_t phase, faultPc, faultCode, faultAddress, lastLayer;
    FrameHandle source[FRAME_SLOTS];
    volatile uint32_t services, state;
    GraphicsChannel graphics;
    DisplayChannel display;
    /* WKUP owns request, MCU publishes the completed report with done. */
    volatile uint32_t initRequest, initDone;
    ProfileChannel measures;
    volatile uint32_t reportReady;
    char report[1280];
    CameraReport camera;
    CpuFeed cpu[CPU_CORES];
    volatile uint32_t masksShown, maskSource, maskLatencyUs;
    volatile uint32_t yoloShown, yoloSource, yoloLatencyUs, previewCopies;
    TransferChannel transfers;
    volatile uint32_t directScale;
    volatile uint32_t grid, pairedShown, pairErrors, pairedId;
} Mailbox;

static inline unsigned boxThreshold(const Mailbox *box)
{
    unsigned value = box->result.boxPercent;
    if (value >= MODEL_PERCENT && value <= 100) return value;
    return box->scene == FACES || box->scene == POSE ? 30 : DEFAULT_BOX_PERCENT;
}

_Static_assert(sizeof(Mailbox) <= 65536, "IPC MPU region overflow");
/* Compile on both ABIs: even a different bool layout in FrameSlot would
 * let the DSP update unrelated counters in an R5F's mailbox. */
_Static_assert(sizeof(FrameSlot) == 48 && offsetof(Mailbox,ai) == 1568 &&
                sizeof(Detection) == 12 && sizeof(YoloOverlay) == 356 &&
                offsetof(Mailbox,scene) == 3052 && offsetof(Mailbox,result.overlay) == 3060 &&
                offsetof(Mailbox,result.vision) == 4484 && offsetof(Mailbox,result.results) == 4532 &&
                sizeof(VisionResult) == 1104 && offsetof(Mailbox,result.boxPercent) == 8948 &&
                offsetof(Mailbox,abi) == 8952 && offsetof(Mailbox,faultAddress) == 8968 &&
                offsetof(Mailbox,source) == 8976,
               "R5F/C75 mailbox layout");
#define MAILBOX ((Mailbox *)0xb0000000U)
static inline void barrier(void) { sharedFence(); }

/* The next 64 KiB is cacheable DDR on both R5Fs. Keep each payload on
 * separate cache lines, with all ownership counters in MAILBOX.
 * WKUP is the sole writer. MCU only reads between submitted and consumed. */
_Static_assert(sizeof(CachedSlot)*BATCH_SLOTS <= 65536, "cached batch area overflow");
static inline Batch *payloadSlot(unsigned slot)
{
    CachedSlot *cached = (CachedSlot *)0xb0010000U;
    return &cached[slot].data;
}
