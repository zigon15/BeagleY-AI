#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "memory_layout.h"
#include "camera.h"
#include "render.h"
#include "video.h"

typedef struct {
    const DmaTransfer *jobs[DMA_DEPTH];
    bool reject, fault;
    uint32_t *independent;
    FrameSlot *loan;
} Simulation;

static bool start(void *arg, unsigned slot, const DmaTransfer *t)
{
    Simulation *s = arg;
    if (s->reject) return false;
    assert(!s->jobs[slot]);
    s->jobs[slot] = t;
    return true;
}

static DmaResult finish(void *arg, unsigned slot, uint32_t timeout)
{
    Simulation *s = arg;
    const DmaTransfer *t = s->jobs[slot];
    assert(t);
    if (!timeout) return DMA_PENDING;
    if (s->fault) return DMA_FAULT;
    if (t->width == WIDTH*2 && !t->fill) {
        if (s->independent) assert(*s->independent == 0xffabcdef);
        if (s->loan) assert(s->loan->refs[SUBMISSION]);
    }
    for (unsigned y = 0; y < t->rows; ++y) {
        uint8_t *dst = (uint8_t *)t->dst+y*t->dstStride;
        if (t->fill) {
            for (unsigned i = 0; i < t->width; i+=4) memcpy(dst+i,&t->color,4);
        } else memcpy(dst,(const uint8_t *)t->src+y*t->srcStride,t->width);
    }
    s->jobs[slot] = NULL;
    return DMA_DONE;
}

static bool deny(void *arg, const DmaTransfer *t)
{
    (void)arg;
    (void)t;
    return false;
}

static void testTransfers(void)
{
    Simulation sim = {0};
    DmaQueue q = {.backend={start,finish,&sim,NULL},.next=UINT32_MAX};
    _Alignas(128) uint8_t src[512], dst[DMA_DEPTH][512];
    for (unsigned i = 0; i < sizeof(src); ++i) src[i] = i;
    memset(dst,0xaa,sizeof(dst));
    DmaFence fences[DMA_DEPTH], extra;
    DmaTransfer t = {dst[0],src,512,512,64,4,128,96,false,0,false};
    uint32_t sizes[] = {64,4096,65536}, cpu[] = {1,50,500}, dma[] = {3,49,100};
    assert(dmaThreshold(sizes,cpu,dma,3) == 65536);
    dma[2] = UINT32_MAX;
    assert(dmaThreshold(sizes,cpu,dma,3) == UINT32_MAX);
    for (unsigned i = 0; i < DMA_DEPTH; ++i) {
        t.dst = dst[i];
        assert(dmaSubmit(&q,&t,&fences[i]) == DMA_PENDING);
        assert(dmaSubmit(&q,&t,&extra) == DMA_BUSY);
    }
    assert(q.count == DMA_DEPTH && dmaDrain(&q,0) == DMA_PENDING);
    assert(dmaDrain(&q,1) == DMA_DONE && !q.count);
    for (unsigned i = 0; i < DMA_DEPTH; ++i) {
        assert(dmaWait(&q,fences[i],0) == DMA_DONE);
        for (unsigned j = 0; j < 512; ++j)
            assert(dst[i][j] == (j%128 < 64 ? src[j/128*96+j%128] : 0xaa));
    }
    t.fill = true;
    t.color = 0x2468ace0;
    assert(dmaSubmit(&q,&t,&extra) == DMA_PENDING);
    assert(dmaWait(&q,fences[0],1) == DMA_INVALID);
    assert(dmaWait(&q,extra,1) == DMA_DONE && !memcmp(t.dst,&t.color,4));
    t.fill = false;
    sim.reject = true;
    assert(dmaSubmit(&q,&t,&extra) == DMA_DONE && q.stats.rejected == 1 && q.stats.cpu == 1);
    t.dstBytes = 447;
    assert(!dmaValid(&t));
    t.dstBytes = 512;
    t.src = t.dst;
    assert(!dmaValid(&t));
    t.src = (void *)(UINTPTR_MAX-10);
    assert(!dmaValid(&t));
    t.src = src;
    t.srcStride = 63;
    assert(!dmaValid(&t));
    t.srcStride = 96;
    q.backend.allowed = deny;
    q.policy = TRANSFER_CPU;
    assert(dmaSubmit(&q,&t,&extra) == DMA_INVALID && q.stats.cpu == 1);
    q.backend.allowed = NULL;
    q.policy = TRANSFER_AUTO;
    sim.reject = false;
    sim.fault = true;
    assert(dmaSubmit(&q,&t,&extra) == DMA_PENDING && dmaDrain(&q,10) == DMA_FAULT);
    assert(q.count == 1 && q.failed && dmaSubmit(&q,&t,&extra) == DMA_FAULT);
}

static void notify(void *arg, FrameStore *s, unsigned bank)
{
    assert(s && bank == VIDEO);
    ++*(unsigned *)arg;
}

static PlaneLoans loans;
static FrameStore store;
static bool bind(unsigned slot, FrameHandle h) { return planeBind(&loans,&store,slot,h); }

static void testRender(void)
{
    static Renderer r;
    static Surface front,back,third,bg,off;
    unsigned n = 0;
    Camera camera = {.frames=&store};
    assert(cameraSubscribe(&camera,(FrameConsumer){notify,&n,2}));
    cameraPublish(&camera,VIDEO,1);
    cameraPublish(&camera,VIDEO,2);
    assert(n == 1);
    FrameInfo f = {WIDTH/2,HEIGHT/2,WIDTH*2,ARGB8888,0,0};
    FrameHandle h = frameBegin(&store,PROCESSED_IMAGE,f);
    memset(framePixels(h),0xff,frameBytes(f));
    assert(framePublishCpu(&store,h,42,55) && frameRetain(&store,h,SUBMISSION));
    ImageView view;
    assert(frameView(&store,h,&view) && view.planeCount == 1 && view.planes[0].bytes == frameBytes(f));
    Simulation sim = {.independent=back+WIDTH/2,.loan=&store.bank[h.bank].slots[h.slot]};
    DmaQueue q = {.backend={start,finish,&sim,NULL},.threshold=4096};
    renderInit(&r,front,back,third,bg,off);
    r.frames = &store;
    r.bind = bind;
    r.buffers[1].initialized = true;
    r.dma = &q;
    Batch b = {.commands=4,.flags=BEGIN_FRAME|END_FRAME};
    b.cmd[0] = (Command){.op=CAMERA_VIEW,.canvas=gfxCanvas(0,0,WIDTH/2,HEIGHT/2)};
    b.cmd[1] = (Command){.op=IMAGE,.canvas=gfxCanvas(0,HEIGHT/2,WIDTH/2,HEIGHT/2),
        .image={h,{0,0,WIDTH/2,HEIGHT/2},{0,0,WIDTH/2,HEIGHT/2},OPAQUE_IMAGE,255}};
    b.cmd[2] = (Command){.op=CLEAR,.canvas=gfxCanvas(WIDTH/2,0,2,1),.rgb=0xffabcdef};
    b.cmd[3] = (Command){.op=CLEAR,.canvas=gfxCanvas(0,HEIGHT/2,1,1),.rgb=0xff112233};
    assert(renderBatch(&r,&b) && !q.count && q.stats.completed == 1);
    assert(back[WIDTH*HEIGHT/2] == 0xff112233 && back[WIDTH*HEIGHT/2+1] == UINT32_MAX);
    b.commands = 3;
    assert(renderBatch(&r,&b) && back[WIDTH*HEIGHT/2] == UINT32_MAX);
    assert(renderBatch(&r,&b) && r.reused == 1 && q.stats.completed == 2);
    sim.independent = NULL;
    b.cmd[1].canvas = gfxCanvas(0,0,WIDTH,HEIGHT);
    b.cmd[1].image.dest = (ImageRect){0,0,WIDTH,HEIGHT};
    /* Fullscreen defaults to a pinned image with a transparent overlay. */
    assert(renderBatch(&r,&b) && !r.imageOnly && sim.loan->refs[DISPLAY_READER] == 1);
    assert(back[WIDTH/2] == 0xffabcdef && !back[0]);
    planeRelease(&loans,&store,1);
    r.directScale = false;
    assert(renderBatch(&r,&b) && !sim.loan->refs[DISPLAY_READER] && back[0] == UINT32_MAX);
    r.directScale = true;
    b.commands = 2;
    assert(renderBatch(&r,&b) && r.imageOnly && !back[WIDTH*HEIGHT/2]);
    assert(sim.loan->refs[DISPLAY_READER] == 1 && !bind(1,h));
    assert(frameRelease(&store,h,SUBMISSION));
    assert(frameInfo(&store,loans.slot[1])->id == 42);
    planeRelease(&loans,&store,1);
    assert(!sim.loan->refs[DISPLAY_READER] && frameRetain(&store,h,SUBMISSION));
    b.cmd[1].canvas = gfxCanvas(0,HEIGHT/2,WIDTH/2,HEIGHT/2);
    b.cmd[1].image.dest = (ImageRect){0,0,WIDTH/2,HEIGHT/2};
    assert(renderBatch(&r,&b) && !r.imageOnly && back[WIDTH*HEIGHT/2] == UINT32_MAX);
    r.back = 2;
    r.buffers[2].initialized = true;
    sim.fault = true;
    assert(!renderBatch(&r,&b) && r.copyFailed && sim.loan->refs[SUBMISSION] && q.count == 1);
}

int main(void)
{
    assert(platformMemoryValid());
    MemoryRegion regions[] = {{128,128,128,0},{128,256,128,0}};
    assert(!regionsValid(regions,2));
    Arena arena = {1,128};
    assert(arenaReserve(&arena,64,64) == (void *)64 && !arenaReserve(&arena,1,1));
    testTransfers();
    testRender();
    printf("@INFO DMA strides, fences, saturation, fallback, overlap, reuse and quarantine passed\r\n");
}
