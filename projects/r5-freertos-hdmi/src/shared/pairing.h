#pragma once
#include "mailbox.h"

/* C75 is the sole writer of the INFERENCE count and the source table.
 * WKUP pins the result with APPLICATION before reading the matching source,
 * then independent SUBMISSION and DISPLAY_READER loans carry it to VSync. */
static inline bool pairedScene(unsigned scene)
{
    return scene == SEGMENTATION || scene == POSE || scene == POSE6D;
}

static inline void retireSources(Mailbox *box)
{
    FramePool *pool = &box->frames.bank[AI_IMAGE];
    uint32_t current = pool->latest;
    barrier();
    for (unsigned i = 0; i < FRAME_SLOTS; ++i) {
        FrameSlot *slot = &pool->slots[i];
        if (!box->source[i].generation || slot->generation == current ||
            slot->refs[APPLICATION] || slot->writing) continue;
        frameRelease(&box->frames,box->source[i],INFERENCE);
        box->source[i] = (FrameHandle){0};
    }
}

static inline bool publishResult(Mailbox *box, FrameHandle result, FrameHandle source, FrameInfo info)
{
    if (result.bank != AI_IMAGE || result.slot >= FRAME_SLOTS) return false;
    FrameHandle *previous = &box->source[result.slot];
    /* A successful frameBegin guarantees this slot has no old consumers. */
    if (previous->generation) frameRelease(&box->frames,*previous,INFERENCE);
    *previous = source;
    if (!framePublishCpu(&box->frames,result,info.id,info.timestamp)) {
        *previous = (FrameHandle){0};
        return false;
    }
    retireSources(box);
    return true;
}
