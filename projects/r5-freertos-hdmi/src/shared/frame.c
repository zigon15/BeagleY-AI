#include "frame.h"
#include <stddef.h>
#if defined(BUILD_WKUP_R5) || defined(BUILD_MCU_R5)
#include <kernel/dpl/CacheP.h>
#define FENCE() __asm__ volatile ("dmb sy" ::: "memory")
#else
#include <stdatomic.h>
#define FENCE() atomic_thread_fence(memory_order_seq_cst)
#endif

/* 0xb4000000..0xb5ffffff assets; 0xb6000000..0xb6ffffff raw;
 * 0xb7000000..0xb7ffffff processed. Each slot owns entire cache lines. */
static uint32_t capacity(unsigned bank)
{
    return bank == ASSETS ? 8U<<20 : 4U<<20;
}

uint32_t frameBytes(FrameInfo f)
{
    static const uint8_t bpp[] = {4,4,2,1,1,2,1,2};
    if (!f.width || !f.height || f.format > RGGB10 ||
        f.stride < f.width*bpp[f.format] || f.stride % bpp[f.format] ||
        ((f.format == NV12 || f.format == YUYV) && (f.width & 1)) ||
        (f.format == NV12 && (f.height & 1)))
        return 0;
    uint64_t bytes = (uint64_t)f.stride*f.height;
    if (f.format == NV12) bytes += bytes/2;
    return bytes <= UINT32_MAX ? (uint32_t)bytes : 0;
}

static bool valid(FrameHandle h)
{
    return h.bank < BANK_COUNT && h.slot < FRAME_SLOTS && h.generation &&
           (h.generation & (FRAME_SLOTS-1)) == h.slot;
}

uint8_t *framePixels(FrameHandle h)
{
    if (!valid(h)) return NULL;
#if defined(BUILD_WKUP_R5) || defined(BUILD_MCU_R5)
    static const uintptr_t base[] = {0xb4000000U,0xb6000000U,0xb7000000U};
    return (uint8_t *)(base[h.bank]+capacity(h.bank)*h.slot);
#else
    static _Alignas(128) uint8_t pixels[BANK_COUNT][FRAME_SLOTS][8U<<20];
    return pixels[h.bank][h.slot];
#endif
}

const uint8_t *frameReadRange(const FrameStore *s, FrameHandle h, uint32_t offset, uint32_t length)
{
    const FrameInfo *info = frameInfo(s,h);
    if (!info || !length) return NULL;
    uint32_t bytes = frameBytes(*info);
    if (offset >= bytes || length > bytes-offset) return NULL;
    uint8_t *p = framePixels(h)+offset;
#if defined(BUILD_WKUP_R5) || defined(BUILD_MCU_R5)
    CacheP_inv(p,length,CacheP_TYPE_ALLD);
#endif
    return p;
}

const uint8_t *frameRead(const FrameStore *s, FrameHandle h)
{
    const FrameInfo *info = frameInfo(s,h);
    return info ? frameReadRange(s,h,0,frameBytes(*info)) : NULL;
}

bool framePublishCpu(FrameStore *s, FrameHandle h, uint32_t id, uint32_t timestamp)
{
    if (!s || !valid(h)) return false;
    FrameSlot *slot = &s->bank[h.bank].slots[h.slot];
    if (!slot->writing || slot->generation != h.generation) return false;
#if defined(BUILD_WKUP_R5) || defined(BUILD_MCU_R5)
    CacheP_wb(framePixels(h),frameBytes(slot->info),CacheP_TYPE_ALLD);
#endif
    return framePublish(s,h,id,timestamp);
}

FrameHandle frameBegin(FrameStore *s, unsigned bank, FrameInfo f)
{
    uint32_t bytes = frameBytes(f);
    if (!s || bank >= BANK_COUNT || !bytes || bytes > capacity(bank))
        return (FrameHandle){0};
    FramePool *p = &s->bank[bank];
    FENCE(); /* withdraw the previous publication before sampling pins */
    for (unsigned i = 0; i < FRAME_SLOTS; ++i) {
        FrameSlot *slot = &p->slots[i];
        if (slot->writing || (p->latest && (p->latest & (FRAME_SLOTS-1)) == i)) continue;
        uint32_t busy = 0;
        for (unsigned j = 0; j < READER_COUNT; ++j) busy |= slot->refs[j];
        if (busy) continue;
        FENCE();
        slot->writing = true;
        slot->info = f;
        p->sequence += FRAME_SLOTS;
        if (!p->sequence) p->sequence = FRAME_SLOTS;
        slot->generation = p->sequence | i;
        return (FrameHandle){slot->generation,bank,i};
    }
    return (FrameHandle){0};
}

bool frameCancel(FrameStore *s, FrameHandle h)
{
    if (!s || !valid(h)) return false;
    FrameSlot *slot = &s->bank[h.bank].slots[h.slot];
    if (!slot->writing || slot->generation != h.generation) return false;
    slot->generation = 0;
    slot->writing = false;
    return true;
}

bool framePublish(FrameStore *s, FrameHandle h, uint32_t id, uint32_t timestamp)
{
    if (!s || !valid(h)) return false;
    FramePool *p = &s->bank[h.bank];
    FrameSlot *slot = &p->slots[h.slot];
    if (!slot->writing || slot->generation != h.generation) return false;
    slot->info.id = id;
    slot->info.timestamp = timestamp;
    slot->writing = false;
    FENCE();
    p->latest = h.generation;
    return true;
}

void frameUnpublish(FrameStore *s, unsigned bank)
{
    if (s && bank < BANK_COUNT) s->bank[bank].latest = 0;
}

const FrameInfo *frameInfo(const FrameStore *s, FrameHandle h)
{
    if (!s || !valid(h)) return NULL;
    const FrameSlot *slot = &s->bank[h.bank].slots[h.slot];
    if (slot->generation != h.generation || slot->writing) return NULL;
    uint32_t n = frameBytes(slot->info);
    return n && n <= capacity(h.bank) ? &slot->info : NULL;
}

FrameHandle frameAcquireLatest(FrameStore *s, unsigned bank, unsigned reader)
{
    if (!s || bank >= BANK_COUNT || reader >= READER_COUNT) return (FrameHandle){0};
    FramePool *p = &s->bank[bank];
    /* Pin first, then recheck before touching even the descriptor. A producer
     * that missed this pin must already have replaced the publication. */
    for (unsigned tries = 0; tries < FRAME_SLOTS; ++tries) {
        uint32_t seq = p->latest;
        if (!seq) break;
        FrameHandle h = {seq,bank,seq & (FRAME_SLOTS-1)};
        volatile uint32_t *count = &p->slots[h.slot].refs[reader];
        if (*count == UINT32_MAX) break;
        ++*count;
        FENCE();
        if (p->latest == seq) {
            FENCE();
            if (frameInfo(s,h)) return h;
        }
        --*count;
    }
    return (FrameHandle){0};
}

bool frameRetain(FrameStore *s, FrameHandle h, unsigned reader)
{
    if (!s || !valid(h) || reader >= READER_COUNT) return false;
    FrameSlot *slot = &s->bank[h.bank].slots[h.slot];
    if (slot->refs[reader] == UINT32_MAX) return false;
    ++slot->refs[reader];
    FENCE();
    if (frameInfo(s,h)) return true;
    --slot->refs[reader];
    return false;
}

bool frameRelease(FrameStore *s, FrameHandle h, unsigned reader)
{
    if (!s || !valid(h) || reader >= READER_COUNT) return false;
    FrameSlot *slot = &s->bank[h.bank].slots[h.slot];
    if (slot->generation != h.generation || !slot->refs[reader]) return false;
    FENCE();
    --slot->refs[reader];
    return true;
}
