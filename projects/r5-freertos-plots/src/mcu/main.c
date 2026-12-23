#include "sample_window.h"
#include "display.h"
#include "plot.h"
#include "render.h"
#include <math.h>
#include <kernel/dpl/CacheP.h>

static Graphics commands;
static Renderer renderer;
static Figure plot;
static float sine[256], cosine[256];
static DisplayChannel channel;
static uint32_t hz;

static bool draw(void *context, const Batch *batch) { return renderBatch(context,batch); }

static void swap(unsigned slot, uint32_t now, bool shown)
{
    (void)slot;
    if (shown) sampleWindow(now,hz);
}

void sampleWorker(void)
{
    DisplayConfig config = {.channel=&channel,.retired=swap,
        .buffers={(void *)0xb1000000U,(void *)0xb1800000U,(void *)0xb2000000U}};
    hz = gtcFrequency();
    if (!hz || displayStart(&config) != RUNNING) return;
    renderInit(&renderer,config.buffers[0],config.buffers[1],config.buffers[2],
               (void *)0xb2800000U,(void *)0xb3000000U);
    plot = plotFigure(gfxCanvas(0,0,WIDTH,HEIGHT));
    Axes *axes = plotSubplot(&plot,1,1,1);
    if (!axes || !plotYLim(axes,-1.1f,1.1f) ||
        !plotLine(axes,NULL,sine,256,0x40caca,"Sine") ||
        !plotLine(axes,NULL,cosine,256,0xf3bb36,"Cosine")) return;
    plotTitle(axes,"Quadrature signals");
    plotXLabel(axes,"Sample");
    MAILBOX->state = 1;
    for (unsigned n = 0;; ++n) {
        DisplayFrame frame;
        if (!displayAcquire(&frame,NULL)) return;
        renderer.back = frame.slot;
        uint32_t start = gtcLow();
        for (unsigned i = 0; i < 256; ++i) {
            float phase = ((i*2+n)%256)*0.0245436926f;
            sine[i] = sinf(phase);
            cosine[i] = cosf(phase);
        }
        gfxBegin(&commands,draw,&renderer);
        if (!plotRender(&commands,&plot) || !gfxPresent(&commands)) return;
        CacheP_wbAll(CacheP_TYPE_ALLD);
        __asm__ volatile ("dsb sy" ::: "memory");
        MAILBOX->lastUs = gtcToUsec(gtcLow()-start,hz);
        if (!displayQueue(&frame,NULL,NULL)) return;
        MAILBOX->errors = channel.underflows;
        MAILBOX->signature = channel.repeated;
        yieldToMonitor();
    }
}
