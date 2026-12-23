#include "transfer.h"
#include <string.h>

static bool extent(const void *p, size_t bytes, uint32_t stride, uint32_t width,
                   uint32_t rows, uintptr_t *end)
{
    uint64_t n = (uint64_t)(rows-1)*stride+width;
    if (!p || stride < width || n > bytes || n > UINTPTR_MAX-(uintptr_t)p) return false;
    *end = (uintptr_t)p+(uintptr_t)n;
    return true;
}

bool dmaValid(const DmaTransfer *t)
{
    uintptr_t d, s;
    if (!t || !t->width || !t->rows ||
        !extent(t->dst,t->dstBytes,t->dstStride,t->width,t->rows,&d)) return false;
    if (t->fill) return !(((uintptr_t)t->dst | t->width | t->dstStride) & 3);
    return extent(t->src,t->srcBytes,t->srcStride,t->width,t->rows,&s) &&
           (s <= (uintptr_t)t->dst || d <= (uintptr_t)t->src);
}

static bool overlaps(const DmaTransfer *a, bool readA, const DmaTransfer *b, bool readB)
{
    if ((readA && a->fill) || (readB && b->fill)) return false;
    uintptr_t x = readA ? (uintptr_t)a->src : (uintptr_t)a->dst;
    uintptr_t y = readB ? (uintptr_t)b->src : (uintptr_t)b->dst;
    uintptr_t lastX = x+(a->rows-1)*(size_t)(readA ? a->srcStride : a->dstStride)+a->width-1;
    uintptr_t lastY = y+(b->rows-1)*(size_t)(readB ? b->srcStride : b->dstStride)+b->width-1;
    return (x>>7) <= (lastY>>7) && (y>>7) <= (lastX>>7);
}

DmaResult dmaSubmit(DmaQueue *q, const DmaTransfer *t, DmaFence *f)
{
    if (!q || !f || !dmaValid(t)) return DMA_INVALID;
    if (q->failed) return DMA_FAULT;
    if (q->backend.allowed && !q->backend.allowed(q->backend.context,t)) {
        ++q->stats.rejected;
        return DMA_INVALID;
    }
    unsigned slot = (q->head+q->count)%DMA_DEPTH;
    bool busy = q->count == DMA_DEPTH;
    for (unsigned i = 0; !busy && i < q->count; ++i) {
        const DmaTransfer *job = &q->jobs[(q->head+i)%DMA_DEPTH];
        busy = overlaps(job,false,t,false) || overlaps(job,true,t,false) || overlaps(job,false,t,true);
    }
    if (busy) {
        ++q->stats.busy;
        return DMA_BUSY;
    }
    uint64_t bytes = (uint64_t)t->width*t->rows;
    if (q->policy != TRANSFER_CPU && (q->policy == TRANSFER_DMA || bytes >= q->threshold) &&
        q->backend.start && q->backend.finish) {
        q->jobs[slot] = *t;
        if (q->backend.start(q->backend.context,slot,&q->jobs[slot])) {
            if (!++q->next) ++q->next;
            q->generations[slot] = q->next;
            *f = (DmaFence){q->next,slot};
            ++q->count;
            ++q->stats.submitted;
            q->stats.bytes += bytes;
            return DMA_PENDING;
        }
        ++q->stats.rejected;
    }
    if (!t->fill && t->deviceSource && q->cpuRead)
        q->cpuRead(t->src,(size_t)(t->rows-1)*t->srcStride+t->width);
    for (size_t y = 0; y < t->rows; ++y) {
        uint8_t *d = (uint8_t *)t->dst+y*t->dstStride;
        if (t->fill) {
            for (size_t i = 0; i < t->width; i += 4) memcpy(d+i,&t->color,4);
        } else memcpy(d,(const uint8_t *)t->src+y*t->srcStride,t->width);
    }
    ++q->stats.cpu;
    q->stats.cpuBytes += bytes;
    *f = (DmaFence){0};
    return DMA_DONE;
}

DmaResult dmaWait(DmaQueue *q, DmaFence f, uint32_t us)
{
    if (!q || f.slot >= DMA_DEPTH || !f.generation ||
        q->generations[f.slot] != f.generation) return DMA_INVALID;
    if (q->failed) return DMA_FAULT;
    while ((f.slot+DMA_DEPTH-q->head)%DMA_DEPTH < q->count) {
        DmaResult status = q->backend.finish(q->backend.context,q->head,us);
        if (status == DMA_PENDING && !us) return status;
        if (status != DMA_DONE) {
            ++q->stats.faults;
            q->failed = true;
            return DMA_FAULT;
        }
        ++q->stats.completed;
        q->head = (q->head+1)%DMA_DEPTH;
        --q->count;
    }
    return DMA_DONE;
}

DmaResult dmaDrain(DmaQueue *q, uint32_t us)
{
    if (!q) return DMA_INVALID;
    if (!q->count) return q->failed ? DMA_FAULT : DMA_DONE;
    unsigned slot = (q->head+q->count-1)%DMA_DEPTH;
    return dmaWait(q,(DmaFence){q->generations[slot],slot},us);
}
