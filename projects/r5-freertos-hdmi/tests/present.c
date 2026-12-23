#include <assert.h>
#include <stdio.h>
#include "present.h"
#include "profile.h"

static void ownership(const Presentation *p)
{
    const unsigned roles[] = {p->front,p->armed,p->ready,p->drawing};
    assert(p->front < SCANOUT_BUFFERS);
    for (unsigned i = 0; i < 4; ++i) {
        assert(roles[i] <= NO_BUFFER);
        for (unsigned j = 0; j < i; ++j)
            assert(roles[i] == NO_BUFFER || roles[i] != roles[j]);
    }
}

static void transitions(void)
{
    Presentation p;
    presentInit(&p);
    assert(!presentVsync(&p,false) && !p.live);
    unsigned first = presentAcquire(&p);
    assert(presentQueue(&p,PRESENT_MAILBOX) == QUEUED);
    unsigned second = presentAcquire(&p);
    assert(first != second && second != p.front);
    assert(presentQueue(&p,PRESENT_MAILBOX) == REPLACED);
    assert(presentArm(&p) == second);
    assert(presentAcquire(&p) == first);
    assert(presentQueue(&p,PRESENT_MAILBOX) == QUEUED);
    assert(presentArm(&p) == NO_BUFFER && presentAcquire(&p) == NO_BUFFER);
    assert(!presentVsync(&p,true) && p.front == 0 && p.armed == second);
    assert(presentVsync(&p,false) && p.front == second && p.live);
    assert(presentAcquire(&p) == 0);
    assert(DEFAULT_PRESENT_MODE == PRESENT_FIFO && DEFAULT_PRESENT_MODE == 0);
    assert(presentQueue(&p,DEFAULT_PRESENT_MODE) == QUEUE_FULL);
    assert(presentArm(&p) == first && p.drawing == 0);
    assert(presentQueue(&p,PRESENT_FIFO) == QUEUED);
    assert(presentVsync(&p,false) && p.front == first);
    assert(presentArm(&p) == 0 && presentVsync(&p,false) && p.front == 0);
    ownership(&p);
}

/* Synthetic refreshes and render completions, including finishes during
 * the narrow window between shadow programming and a confirmed latch. */
static void simulate(enum PresentMode mode, unsigned work)
{
    Presentation p;
    presentInit(&p);
    unsigned id[SCANOUT_BUFFERS] = {0};
    unsigned produced = 0, shown = 0, lost = 0, last = 0, remaining = 0;
    for (unsigned t = 0; t < 60000; ++t) {
        if (t%100 == 96) {
            unsigned slot = presentArm(&p);
            if (slot != NO_BUFFER && mode == PRESENT_MAILBOX)
                assert(id[slot] == produced);
        }
        if (t%100 == 0 && presentVsync(&p,false)) {
            assert(id[p.front] > last);
            if (mode == PRESENT_FIFO) assert(id[p.front] == last+1);
            last = id[p.front];
            ++shown;
        }
        if (p.drawing == NO_BUFFER && presentAcquire(&p) != NO_BUFFER)
            remaining = work;
        if (p.drawing != NO_BUFFER && (!remaining || !--remaining)) {
            unsigned slot = p.drawing;
            enum QueueResult result = presentQueue(&p,mode);
            if (result != QUEUE_FULL) {
                id[slot] = ++produced;
                lost += result == REPLACED;
            }
        }
        ownership(&p);
        assert(produced == shown+lost+(p.armed != NO_BUFFER)+(p.ready != NO_BUFFER));
    }
    if (mode == PRESENT_FIFO) assert(lost == 0);
    if (work < 90) {
        assert(shown >= 598);
        if (mode == PRESENT_MAILBOX) assert(lost > 0);
    }
    /* A 1.23-refresh render need not wait for a second refresh to start. */
    if (work == 123) assert(shown >= 485 && shown <= 488);
}

/* Drive the same producer fence and buffer transitions used in firmware.
 * VSync may retire only an armed frame, never an empty refresh. */
static void pacedFifo(bool delaySwap)
{
    enum { PERIOD = 16667, GENERATE = 5807, RENDER = 15463, FRAMES = 120 };
    Presentation p;
    presentInit(&p);
    const uint32_t seed = UINT32_MAX-2; /* cross wrap during warmup */
    uint32_t issued = seed, retired = seed;
    unsigned starts[FRAMES], id[SCANOUT_BUFFERS] = {0};
    unsigned sampling = 0, drawing = 0, started = 0, drawn = 0, shown = 0;
    unsigned repeats = 0;
    for (unsigned t = 0; t < (FRAMES+6)*PERIOD && shown < FRAMES; ++t) {
        if (t%PERIOD == 0) {
            bool busy = delaySwap && t == 40*PERIOD;
            if (presentVsync(&p,busy)) {
                assert(id[p.front] == shown);
                if (shown >= 2 && !delaySwap)
                    assert(t-starts[shown] == 2*PERIOD);
                ++shown;
                ++retired;
            } else if (p.live) {
                ++repeats;
            }
            presentArm(&p);
        }
        if (sampling && --sampling == 0)
            ++issued;
        if (drawing && --drawing == 0) {
            id[p.drawing] = drawn++;
            assert(presentQueue(&p,PRESENT_FIFO) == QUEUED);
            presentArm(&p);
        }
        if (!sampling && started < FRAMES && sequenceReached(retired,fifoFence(issued))) {
            if (started >= 2)
                assert(t%PERIOD == 0 && shown == started-1);
            starts[started++] = t;
            sampling = GENERATE;
        }
        if (!drawing && drawn < issued-seed) {
            assert(presentAcquire(&p) != NO_BUFFER);
            drawing = RENDER;
        }
        assert(started-shown <= 2);
        ownership(&p);
    }
    assert(shown == FRAMES && repeats == (unsigned)delaySwap && issued == retired);
}

static void switchModes(void)
{
    /* Mailbox replacement resolves a frame even though it never reaches
     * VSync. A subsequent FIFO wait must count that retirement. */
    Presentation p;
    presentInit(&p);
    uint32_t retired = 0;
    for (unsigned i = 0; i < 5; ++i) {
        assert(presentAcquire(&p) != NO_BUFFER);
        if (presentQueue(&p,PRESENT_MAILBOX) == REPLACED) ++retired;
    }
    assert(retired == 4 && sequenceReached(retired,fifoFence(5)));
    assert(!sequenceReached(retired,fifoFence(6)));
    assert(presentArm(&p) != NO_BUFFER && presentVsync(&p,false));
    assert(sequenceReached(++retired,fifoFence(6)));
    /* Starting over after a partial frame rebases on retired, regardless
     * of how many command batches had been sent before the retry. */
    assert(sequenceReached(retired,fifoFence(retired+1)));
    assert(!sequenceReached(retired,fifoFence(retired+2)));
}

static void statistics(void)
{
    Profile p = {0};
    FrameSample s = {.start=UINT32_MAX-23, .ready=UINT32_MAX-3};
    assert(!profileRender(&p,&s,NULL) && !p.count);
    s.ticket = 1;
    RenderStats counters = {.value={[DIRTY_SPANS]=13}};
    for (unsigned i = 0; i < PROFILE_FRAMES; ++i) {
        s.ticks[STROKES] = i;
        s.ticks[RGB_CONVERT] = i%2 ? 0 : i+1;
        s.ticks[RGB_BINS] = i%2 ? 0 : 7;
        assert(profileRender(&p,&s,&counters));
        assert(profileResolve(&p,&s,5,i%2 == 0) == (i+1 == PROFILE_FRAMES));
    }
    TimeRange draw = profileRange(&p,STROKES);
    assert(draw.min == 0 && draw.max == 119 && draw.average == 59);
    assert(draw.p95 == 113 && draw.p99 == 118 && p.shown == 60 && p.dropped == 60);
    assert(p.totals[DIRTY_SPANS] == 1560);
    assert(p.rgbCount == 60 && profileRange(&p,RGB_CONVERT).average == 60);
    assert(profileRange(&p,RGB_BINS).min == 7);
    assert(profileRange(&p,TOTAL_TIME).min == 29 && profileRange(&p,READY_WAIT).max == 9);
    assert(!profileRender(&p,&s,NULL) && !profileResolve(&p,&s,10,true));
    s.ticket = 2;
    assert(profileRender(&p,&s,NULL) && p.count == 1 && profileRange(&p,STROKES).min == 119);
    assert(!p.shown && !p.dropped && !p.totals[DIRTY_SPANS]);
    assert(!p.rgbCount && !profileRange(&p,RGB_BINS).max);
    assert(!profileResolve(&p,&s,UINT32_MAX-9,true) && !profileFps10(&p,60000));
    assert(profileRender(&p,&s,NULL) && !profileResolve(&p,&s,990,true));
    assert(profileFps10(&p,60000) == 600);
}

int main(void)
{
    transitions();
    pacedFifo(false);
    pacedFifo(true);
    switchModes();
    for (unsigned i = 20; i <= 180; ++i) {
        simulate(PRESENT_MAILBOX,i);
        simulate(PRESENT_FIFO,i);
    }
    statistics();
    puts("@INFO Triple buffering, VSync pacing, delayed swaps, mode changes and wraparound passed\r");
    return 0;
}
