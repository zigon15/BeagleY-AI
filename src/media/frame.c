#include "frame.h"
#include <stddef.h>
#include "coherence.h"
#define FENCE() sharedFence()

#if defined(BUILD_WKUP_R5) || defined(BUILD_MCU_R5) || defined(BUILD_C75X)
#include "memory_layout.h"
#else
#define FRAME_CAPACITIES {8U<<20,4U<<20,4U<<20,4U<<20}
#endif

static uint32_t capacity(unsigned bank)
{
    static const uint32_t bytes[BANK_COUNT] = FRAME_CAPACITIES;
    return bank < BANK_COUNT ? bytes[bank] : 0;
}

bool frameLayoutValid(void)
{
#if defined(BUILD_WKUP_R5) || defined(BUILD_MCU_R5) || defined(BUILD_C75X)
    static const uintptr_t base[BANK_COUNT] = FRAME_BASES;
    for (unsigned i = 0; i < BANK_COUNT; ++i) {
        if (!capacity(i)) continue;
        uint64_t end = base[i]+(uint64_t)capacity(i)*frameBankSlots(i);
        if (!base[i] || ((base[i]|capacity(i)) & 127) || end > UINTPTR_MAX) return false;
        for (unsigned j = 0; j < i; ++j) {
            if (capacity(j) && base[j] < end &&
                base[i] < base[j]+(uint64_t)capacity(j)*frameBankSlots(j)) return false;
        }
    }
#endif
    return true;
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
    unsigned slots = frameBankSlots(h.bank);
    return h.bank < BANK_COUNT && h.slot < slots && h.generation &&
           (h.generation & (slots-1)) == h.slot;
}

uint8_t *framePixels(FrameHandle h)
{
    if (!valid(h)) return NULL;
#if defined(BUILD_WKUP_R5) || defined(BUILD_MCU_R5) || defined(BUILD_C75X)
    static const uintptr_t base[BANK_COUNT] = FRAME_BASES;
    return (uint8_t *)(base[h.bank]+capacity(h.bank)*h.slot);
#else
    static _Alignas(128) uint8_t pixels[BANK_COUNT][VIDEO_SLOTS][8U<<20];
    return pixels[h.bank][h.slot];
#endif
}

bool frameView(const FrameStore *store, FrameHandle handle, ImageView *view)
{
    const FrameInfo *f = frameInfo(store,handle);
    if (!view || !f) return false;
    size_t first = (size_t)f->stride*f->height;
    const uint8_t *data = framePixels(handle);
    *view = (ImageView){.width=f->width,.height=f->height,.format=f->format,.planeCount=1,
                       .planes={{data,first,f->stride}}};
    if (f->format == NV12) {
        view->planes[1] = (ImagePlane){data+first,first/2,f->stride};
        view->planeCount = 2;
    }
    return true;
}

const uint8_t *frameReadRange(const FrameStore *s, FrameHandle h, uint32_t offset, uint32_t length)
{
    const FrameInfo *info = frameInfo(s,h);
    if (!info || !length) return NULL;
    uint32_t bytes = frameBytes(*info);
    if (offset >= bytes || length > bytes-offset) return NULL;
    uint8_t *p = framePixels(h)+offset;
    cachePrepareCpuRead(p,length);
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
    cachePrepareDeviceRead(framePixels(h),frameBytes(slot->info));
    return framePublish(s,h,id,timestamp);
}

FrameHandle frameBegin(FrameStore *s, unsigned bank, FrameInfo f)
{
    uint32_t bytes = frameBytes(f);
    if (!s || bank >= BANK_COUNT || !bytes || bytes > capacity(bank))
        return (FrameHandle){0};
    FramePool *p = &s->bank[bank];
    unsigned slots = frameBankSlots(bank);
    FENCE(); /* withdraw the previous publication before sampling pins */
    for (unsigned i = 0; i < slots; ++i) {
        FrameSlot *slot = &p->slots[i];
        if (slot->writing || (p->latest && (p->latest & (slots-1)) == i)) continue;
        uint32_t busy = 0;
        for (unsigned j = 0; j < READER_COUNT; ++j) busy |= slot->refs[j];
        if (busy) continue;
        FENCE();
        slot->writing = true;
        slot->info = f;
        p->sequence += slots;
        if (!p->sequence) p->sequence = slots;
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
    unsigned slots = frameBankSlots(bank);
    for (unsigned tries = 0; tries < slots; ++tries) {
        uint32_t seq = p->latest;
        if (!seq) break;
        FrameHandle h = {seq,bank,seq & (slots-1)};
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
