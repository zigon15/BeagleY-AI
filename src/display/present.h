#pragma once
#include "presentation.h"

/* Only the MCU render task and the DSS interrupt touch this state. The
 * task masks IRQs during transitions. An armed address is immutable until
 * the GO bit clears at a refresh boundary. */
enum { NO_BUFFER = SCANOUT_BUFFERS };
typedef struct {
    unsigned front, armed, ready, drawing;
    bool live;
} Presentation;

static inline void presentInit(Presentation *p)
{
    *p = (Presentation){.front=0, .armed=NO_BUFFER, .ready=NO_BUFFER, .drawing=NO_BUFFER};
}

static inline unsigned presentAcquire(Presentation *p)
{
    if (p->drawing != NO_BUFFER)
        return NO_BUFFER;
    for (unsigned i = 1; i < SCANOUT_BUFFERS; ++i) {
        unsigned slot = (p->front+i) % SCANOUT_BUFFERS;
        if (slot != p->armed && slot != p->ready) {
            p->drawing = slot;
            return slot;
        }
    }
    return NO_BUFFER;
}

enum QueueResult { QUEUE_FULL, QUEUED, REPLACED };
static inline enum QueueResult presentQueue(Presentation *p, enum PresentMode mode)
{
    bool replace = p->ready != NO_BUFFER;
    if (p->drawing == NO_BUFFER || (replace && mode == PRESENT_FIFO))
        return QUEUE_FULL;
    p->ready = p->drawing;
    p->drawing = NO_BUFFER;
    return replace ? REPLACED : QUEUED;
}

static inline unsigned presentArm(Presentation *p)
{
    if (p->armed != NO_BUFFER || p->ready == NO_BUFFER)
        return NO_BUFFER;
    p->armed = p->ready;
    p->ready = NO_BUFFER;
    return p->armed;
}

static inline bool presentVsync(Presentation *p, bool goBusy)
{
    if (p->armed == NO_BUFFER || goBusy)
        return false;
    p->front = p->armed;
    p->armed = NO_BUFFER;
    p->live = true;
    return true;
}
