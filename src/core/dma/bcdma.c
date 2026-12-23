#include "bcdma.h"
#include "gtc_time.h"
#include <drivers/udma.h>
#include <kernel/dpl/CacheP.h>
#include <kernel/dpl/ClockP.h>
#include <kernel/dpl/SemaphoreP.h>

/* One owner for DMASS0 block copies. CSI uses DMASS1; VPAC uses UTC.
 * Each request has its own cache-line isolated descriptor and fill pattern. */
typedef struct {
    _Alignas(UDMA_CACHELINE_ALIGNMENT) uint8_t tr[UDMA_GET_TRPD_TR15_SIZE(1U)];
    _Alignas(128) uint32_t color[32];
} Packet;
typedef struct {
    Udma_DrvObject driver;
    Udma_ChObject channel;
    Udma_EventObject event;
    SemaphoreP_Object completed;
    const MemoryRegion *regions;
    unsigned count;
    BcdmaProfile *profile;
    Packet packets[DMA_DEPTH];
    _Alignas(UDMA_CACHELINE_ALIGNMENT) uint8_t ring[UDMA_CACHELINE_ALIGNMENT];
} Engine;
static Engine engine;
_Static_assert(sizeof(engine.ring) >= DMA_DEPTH*sizeof(uint64_t),"ring capacity");

static void complete(Udma_EventHandle event, uint32_t type, void *arg)
{
    (void)event;
    Engine *e = arg;
    if (type == UDMA_EVENT_TYPE_DMA_COMPLETION) {
        ++e->profile->irqCount;
        SemaphoreP_post(&e->completed);
    }
}

static bool allowed(Engine *e, const void *p, size_t n, bool write)
{
    for (unsigned i = 0; i < e->count; ++i) {
        MemoryRegion r = e->regions[i];
        if ((r.flags & MEMORY_DEVICE) && !(write && (r.flags & MEMORY_READONLY)) &&
            n <= r.bytes && (uintptr_t)p-r.base <= r.bytes-n) return true;
    }
    return false;
}

static bool permitted(void *ctx, const DmaTransfer *t)
{
    return allowed(ctx,t->dst,(t->rows-1)*t->dstStride+t->width,true) &&
           (t->fill || allowed(ctx,t->src,(t->rows-1)*t->srcStride+t->width,false));
}

static bool start(void *ctx, unsigned slot, const DmaTransfer *t)
{
    Engine *e = ctx;
    /* Adjacent CPU writers must never share destination cache lines. */
    if ((((uintptr_t)t->dst | t->width | t->dstStride) & 63) ||
        t->rows > UINT16_MAX || t->width > UINT16_MAX ||
        t->dstStride > INT32_MAX || t->srcStride > INT32_MAX)
        return false;
    uint32_t begin = gtcLow();
    Packet *p = &e->packets[slot];
    UdmaUtils_makeTrpdTr15(p->tr,1,Udma_chGetCqRingNum(&e->channel));
    CSL_UdmapTR15 *tr = UdmaUtils_getTrpdTr15Pointer(p->tr,0);
    tr->flags = CSL_FMK(UDMAP_TR_FLAGS_TYPE,CSL_UDMAP_TR_FLAGS_TYPE_4D_BLOCK_MOVE_REPACKING_INDIRECTION) |
                CSL_FMK(UDMAP_TR_FLAGS_EOL,CSL_UDMAP_TR_FLAGS_EOL_MATCH_SOL_EOL) |
                CSL_FMK(UDMAP_TR_FLAGS_EVENT_SIZE,CSL_UDMAP_TR_FLAGS_EVENT_SIZE_COMPLETION) |
                CSL_FMK(UDMAP_TR_FLAGS_EOP,1U);
    tr->fmtflags = 0;
    tr->icnt0 = tr->dicnt0 = t->width;
    tr->icnt1 = tr->dicnt1 = t->rows;
    tr->icnt2 = tr->icnt3 = tr->dicnt2 = tr->dicnt3 = 1;
    tr->dim1 = t->srcStride;
    tr->ddim1 = t->dstStride;
    tr->dim2 = tr->dim3 = tr->ddim2 = tr->ddim3 = 0;
    tr->addr = (uintptr_t)t->src;
    tr->daddr = (uintptr_t)t->dst;
    if (t->fill) {
        for (unsigned i = 0; i < 32; ++i) p->color[i] = t->color;
        tr->addr = (uintptr_t)p->color;
        tr->icnt0 = tr->dicnt0 = 64;
        tr->icnt1 = tr->dicnt1 = t->width/64;
        tr->icnt2 = tr->dicnt2 = t->rows;
        tr->dim1 = 0;
        tr->ddim1 = 64;
        tr->ddim2 = t->dstStride;
    }
    uint32_t prepared = gtcLow();
    /* The R5 cache is much smaller than the multi-MiB rectangles. Publish
     * source and descriptor, and evict old destination lines before GO. */
    CacheP_wbInvAll(CacheP_TYPE_ALLD);
    __asm__ volatile ("dsb sy" ::: "memory");
    uint32_t flushed = gtcLow();
    int rc = Udma_ringQueueRaw(Udma_chGetFqRingHandle(&e->channel),(uintptr_t)p->tr);
    e->profile->prepareTicks += prepared-begin;
    e->profile->cacheTicks += flushed-prepared;
    e->profile->submitTicks += gtcLow()-flushed;
    return rc == UDMA_SOK;
}

static DmaResult finish(void *ctx, unsigned slot, uint32_t us)
{
    Engine *e = ctx;
    uint64_t addr;
    uint32_t startTick = gtcLow();
    uint64_t startUs = ClockP_getTimeUsec();
    for (;;) {
        int rc = Udma_ringDequeueRaw(Udma_chGetCqRingHandle(&e->channel),&addr);
        if (rc == UDMA_SOK) break;
        if (rc != UDMA_ETIMEOUT) return DMA_FAULT;
        if (!us) return DMA_PENDING;
        uint64_t elapsed = ClockP_getTimeUsec()-startUs;
        if (elapsed >= us) return DMA_FAULT;
        /* The ring is authoritative. A single wakeup can cover several jobs. */
        SemaphoreP_pend(&e->completed,ClockP_usecToTicks(us-elapsed)+1);
    }
    uint8_t *p = e->packets[slot].tr;
    if (addr != (uintptr_t)p) return DMA_FAULT;
    CacheP_wbInvAll(CacheP_TYPE_ALLD);
    __asm__ volatile ("dsb sy" ::: "memory");
    e->profile->waitTicks += gtcLow()-startTick;
    return UdmaUtils_getTrpdTr15Response(p,1,0) == CSL_UDMAP_TR_RESPONSE_STATUS_COMPLETE
        ? DMA_DONE : DMA_FAULT;
}

bool bcdmaOpen(DmaBackend *out, const MemoryRegion *regions, unsigned count, BcdmaProfile *profile)
{
    Engine *e = &engine;
    if (!out || !profile || e->profile || !regionsValid(regions,count)) return false;
    e->regions = regions;
    e->count = count;
    e->profile = profile;
    Udma_InitPrms init;
    if (UdmaInitPrms_init(UDMA_INST_ID_BCDMA_0,&init)) return false;
    init.skipGlobalEventReg = true;
    if (Udma_init(&e->driver,&init) || SemaphoreP_constructBinary(&e->completed,0)) return false;
    Udma_ChPrms ch;
    Udma_ChTxPrms tx;
    Udma_ChRxPrms rx;
    const uint32_t type = UDMA_CH_TYPE_TR_BLK_COPY;
    UdmaChPrms_init(&ch,type);
    ch.fqRingPrms.ringMem = e->ring;
    ch.fqRingPrms.ringMemSize = sizeof(e->ring);
    ch.fqRingPrms.elemCnt = DMA_DEPTH;
    UdmaChTxPrms_init(&tx,type);
    UdmaChRxPrms_init(&rx,type);
    if (Udma_chOpen(&e->driver,&e->channel,type,&ch) ||
        Udma_chConfigTx(&e->channel,&tx) || Udma_chConfigRx(&e->channel,&rx)) return false;
    Udma_EventPrms event;
    UdmaEventPrms_init(&event);
    event.eventMode = UDMA_EVENT_MODE_EXCLUSIVE;
    event.chHandle = &e->channel;
    event.eventCb = complete;
    event.appData = e;
    if (Udma_eventRegister(&e->driver,&e->event,&event) || Udma_chEnable(&e->channel)) return false;
    profile->channel = Udma_chGetNum(&e->channel);
    profile->available = 1;
    *out = (DmaBackend){start,finish,e,permitted};
    return true;
}
