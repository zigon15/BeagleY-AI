#pragma once
#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>

/* Pixels live in fixed DDR arenas. Only these descriptors and per-reader
 * counts cross cores in the uncached mailbox. No addresses in commands. */
enum PixelFormat { XRGB8888, ARGB8888, RGB565, GRAY8, NV12, YUYV, RGGB8, RGGB10 };
enum FrameBank { ASSETS, RAW_CAPTURE, VIDEO, PROCESSED_IMAGE, BANK_COUNT };
enum FrameReader { APPLICATION, SUBMISSION, DISPLAY_READER, PROCESSOR, INFERENCE, DIAGNOSTIC, READER_COUNT };
#ifndef FRAME_SLOTS
#define FRAME_SLOTS 4
#endif
#ifndef VIDEO_SLOTS
#define VIDEO_SLOTS FRAME_SLOTS
#endif
_Static_assert(VIDEO_SLOTS >= FRAME_SLOTS && (VIDEO_SLOTS & (VIDEO_SLOTS-1)) == 0 &&
               VIDEO_SLOTS <= 65536, "video slot encoding");
static inline unsigned frameBankSlots(unsigned bank)
{
    return bank == VIDEO ? VIDEO_SLOTS : FRAME_SLOTS;
}
_Static_assert(FRAME_SLOTS >= 2 && (FRAME_SLOTS & (FRAME_SLOTS-1)) == 0 &&
               FRAME_SLOTS <= 65536, "generation encodes a 16-bit slot");
typedef struct {
    uint16_t width, height, stride, format;
    uint32_t id, timestamp; /* source sequence and low GTC ticks at the DMA completion IRQ */
} FrameInfo;
typedef struct {
    uint32_t generation;
    uint16_t bank, slot;
} FrameHandle;
typedef struct {
    FrameInfo info;
    volatile uint32_t generation, refs[READER_COUNT];
    bool writing;
} FrameSlot;
typedef struct {
    FrameSlot slots[VIDEO_SLOTS]; /* maximum descriptors, pixels allocated per bank */
    volatile uint32_t latest; /* generation, low bits encode the slot */
    uint32_t sequence;
} FramePool;
typedef struct {
    FramePool bank[BANK_COUNT];
} FrameStore;

/* Borrowed device views: retain the handle until the last device completes.
 * Use frameReadRange for CPU access to immutable pixels. */
typedef struct { const uint8_t *data; size_t bytes, stride; } ImagePlane;
typedef struct {
    unsigned width, height, format, planeCount;
    ImagePlane planes[3];
} ImageView;
bool frameView(const FrameStore *store, FrameHandle handle, ImageView *view);

/* One producer per bank; one serialized caller per reader (including ISRs).
 * The producer owns writable pixels from Begin to Cancel/Publish. Publish
 * follows DMA completion; PublishCpu also writes back the CPU cache.
 * Retain requires an existing loan. AcquireLatest takes an independent loan.
 * Use frameRead() for CPU reads, framePixels() for device addresses. Keep
 * the reference until the last asynchronous device read completes. */
uint32_t frameBytes(FrameInfo info);
bool frameLayoutValid(void);
uint8_t *framePixels(FrameHandle h);
FrameHandle frameBegin(FrameStore *s, unsigned bank, FrameInfo info);
bool framePublish(FrameStore *s, FrameHandle h, uint32_t id, uint32_t timestamp);
bool framePublishCpu(FrameStore *s, FrameHandle h, uint32_t id, uint32_t timestamp);
bool frameCancel(FrameStore *s, FrameHandle h);
void frameUnpublish(FrameStore *s, unsigned bank);
FrameHandle frameAcquireLatest(FrameStore *s, unsigned bank, unsigned reader);
bool frameRetain(FrameStore *s, FrameHandle h, unsigned reader);
bool frameRelease(FrameStore *s, FrameHandle h, unsigned reader);
const FrameInfo *frameInfo(const FrameStore *s, FrameHandle h);
const uint8_t *frameRead(const FrameStore *s, FrameHandle h);
/* Invalidate only the requested part of a pinned, immutable frame. */
const uint8_t *frameReadRange(const FrameStore *s, FrameHandle h, uint32_t offset, uint32_t length);
