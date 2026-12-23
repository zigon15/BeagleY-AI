/* A packed DDR ring and a dedicated SA3UL output. A NULL
 * marker follows all in-flight work through the two FIFO queues. Only
 * after the SD task consumes it may the manager verify, retry or close. */
#include <string.h>
#include <stddef.h>
#include <stdatomic.h>
#ifdef HOST_PIPELINE
#include "sim.h"
#else
#include "FreeRTOS.h"
#include "queue.h"
#include "task.h"
#endif
#include "pipeline.h"
#include "accelerator.h"
#include "update.h"
#include "ethernet.h"

/* Never initialize this section before the memory test. Queue controls
 * stay in SRAM so recovery and idle tasks can run even without DDR. */
static struct PayloadPool {
    uint8_t data[POOL_BYTES];
    uint8_t stream[2][STREAM_BYTES];
    Window buffers[INPUTS];
    Window *entries[3][INPUTS], *batch[MAX_WRITE / 8192];
} pool __attribute__((section(".ddrpool"), aligned(128)));
_Static_assert(sizeof(pool) <= (31 << 20), "DDR pool must end before Ethernet descriptors");
_Static_assert(offsetof(struct PayloadPool, stream) % (2 * STREAM_BYTES) == 0, "stream MPU alignment");
/* The SHA copy is discarded. Keep it with the uncached descriptors so
 * no cache lines have to be cleaned or invalidated for its lifetime. */
static uint8_t output[TRANSFER_CAPACITY] __attribute__((section(".netdma"), aligned(128)));
unsigned inflight = 12, writeKiB = 1008, sampleMiB = 64;

bool pipeline_dma(const void *data, uint32_t bytes)
{
    uintptr_t offset = (uintptr_t)data - (uintptr_t)pool.data;
    return bytes && bytes <= MAX_WRITE && !(offset & 127) && offset <= POOL_BYTES - bytes;
}

/* MMC1 writes one buffer while SA3UL hashes the other in place. Only
 * these two buffers have the noncacheable MPU mapping used by both drivers. */
uint8_t *streamBuffer(unsigned index) { return pool.stream[index]; }

bool stream_dma(const void *data, uint32_t bytes)
{
    return bytes && bytes <= STREAM_BYTES && (data == pool.stream[0] || data == pool.stream[1]);
}

/* The manager owns the payload ring before a job and after its stop marker
 * drains through the SD task. The network descriptors live separately.
 * Keep room for the final sector even at the 22-bit packet limit. */
_Static_assert(2 * READBACK_BYTES <= POOL_BYTES && READBACK_BYTES == SA3UL_PACKET_MAX + 1,
               "two sector-aligned SHA buffers must fit the idle payload ring");
uint8_t *readbackBuffer(unsigned index) { return pool.data + index * READBACK_BYTES; }
uint8_t *hashOutput(void) { return output; }

typedef struct {
    StaticQueue_t control;
    QueueHandle_t handle;
} Queue;
static Queue available, received, verified;
static TaskHandle_t rxWorker, manager;
static struct {
    TransferProgress *progress;
    uint64_t size, done;
    unsigned slot, chunk, slots;
    uint32_t lba, scratchSpan;
    atomic_bool stop, fatal;
} job;
PipelineStats stats;

/* Worker wall intervals include DMA waits and preemption. Serialize only
 * their boundaries. Pair times include the three-way intersection. */
static void stage(unsigned source, bool begin)
{
    static unsigned active;
    static uint64_t previous;
    enum { RX = 1 << RX_EVENT, SHA = 1 << SHA_EVENT, SD = 1 << SD_EVENT };
    taskENTER_CRITICAL();
    uint64_t now = microseconds(), delta = now - previous;
    if ((active & (RX | SHA)) == (RX | SHA)) stats.overlapUs[0] += delta;
    if ((active & (RX | SD)) == (RX | SD)) stats.overlapUs[1] += delta;
    if ((active & (SHA | SD)) == (SHA | SD)) stats.overlapUs[2] += delta;
    if (active == (RX | SHA | SD)) stats.overlapUs[3] += delta;
    previous = now;
    if (begin) active |= 1U << source;
    else active &= ~(1U << source);
    taskEXIT_CRITICAL();
}

static void put(Queue *q, Window *item)
{
    BaseType_t sent = xQueueSend(q->handle, &item, portMAX_DELAY);
    configASSERT(sent == pdPASS);
}

static Window *get(Queue *q)
{
    Window *item = NULL;
    BaseType_t ok = xQueueReceive(q->handle, &item, portMAX_DELAY);
    configASSERT(ok == pdPASS);
    return item;
}

void pipeline_init(void)
{
    Queue *queues[] = { &available, &received, &verified };
    for (unsigned i = 0; i < 3; ++i) {
        Queue *q = queues[i];
        q->handle = xQueueCreateStatic(INPUTS, sizeof(Window *), (uint8_t *)pool.entries[i], &q->control);
        configASSERT(q->handle);
    }
}

static void fail(void)
{
    job.fatal = true;
    job.stop = true;
}

static Window *reserve(uint64_t offset, bool required)
{
    if (offset >= job.size) return NULL;
    Window *w;
    if (xQueueReceive(available.handle, &w, 0) != pdPASS) {
        if (!required) return NULL;
        uint64_t start = microseconds();
        w = get(&available);
        stats.bufferUs += microseconds() - start;
        ++stats.blocked;
    }
    unsigned used = job.slots - uxQueueMessagesWaiting(available.handle);
    if (used > stats.peak) stats.peak = used;
    uint64_t left = job.size - offset;
    *w = (Window){.dest = w->dest, .op = slot_op(job.slot), .offset = offset,
                  .bytes = left < job.chunk ? (uint32_t)left : job.chunk};
    return w;
}

void rxTask(void *arg)
{
    (void)arg;
    rxWorker = xTaskGetCurrentTaskHandle();
    pipeline_register(RX_EVENT);
    for (;;) {
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
#ifdef NETBOOT_RX_LAB
        rxBegin(rxWorker);
#endif
        Window *active[MAX_LEAD];
        unsigned n = 0;
        uint64_t offset = job.done;
        stats.lastPacket = 0;
        while (!job.stop && (n || offset < job.size)) {
            while (n < stats.depth && offset < job.size) {
                Window *c = reserve(offset, n == 0);
                if (!c) break;
                active[n++] = c;
                offset += c->bytes;
            }
            if (n > stats.leadPeak) stats.leadPeak = n;
            stage(RX_EVENT, true);
            bool ok = !job.stop && receive_windows(active, n);
            stage(RX_EVENT, false);
            if (!ok) {
                if (!job.stop) fail();
                break;
            }
            ++stats.received;
            put(&received, active[0]);
            --n;
            memmove(active, active + 1, n * sizeof(*active));
        }
        while (n) put(&available, active[--n]);
#ifdef NETBOOT_RX_LAB
        rxEnd();
#endif
        put(&received, NULL);
    }
}

void hashTask(void *arg)
{
    (void)arg;
    pipeline_register(SHA_EVENT);
    for (;;) {
        Window *c = get(&received);
        if (!c) {
            put(&verified, NULL);
            continue;
        }
        if (!job.stop) {
            uint8_t digest[32];
            uint64_t start = microseconds();
            stage(SHA_EVENT, true);
            bool ok = window_digest_to(c->dest, output, c->bytes, digest);
            stage(SHA_EVENT, false);
            stats.hashUs += microseconds() - start;
            if (!ok) {
                fail();
            } else if (memcmp(c->digest, digest, sizeof(digest))) {
                ++perf.bad_chunks;
                /* Drain and restart at the first uncommitted byte. */
                job.stop = true;
            } else {
                ++perf.chunks;
                ++stats.verified;
                put(&verified, c);
                continue;
            }
        }
        put(&available, c);
    }
}

static bool writeBatch(const Window *c, uint32_t bytes)
{
    uint32_t blocks = (bytes + SECTOR - 1) / SECTOR;
    if (!job.slot && !c->offset && (c->dest[0] != 0x30 || c->dest[1] != 0x82))
        return false;
    memset(c->dest + bytes, 0, blocks * SECTOR - bytes);
    uint64_t offset = job.scratchSpan ? c->offset % job.scratchSpan : c->offset;
    uint64_t start = microseconds();
    stage(SD_EVENT, true);
    bool ok = card_write(job.lba + (uint32_t)(offset / SECTOR), c->dest, blocks);
    stage(SD_EVENT, false);
    if (!ok) return false;
    uint64_t elapsed = microseconds() - start;
    unsigned bin = 0;
    while (bin < 31 && elapsed > (1ULL << bin)) ++bin;
    ++stats.histogram[bin];
    stats.writeUs += elapsed;
    ++stats.writes;
    perf.write += elapsed;
    perf.written += bytes;
    WriteStats *s = &perf.files[job.slot];
    s->bytes += blocks * SECTOR;
    s->usec += elapsed;
    ++s->calls;
    if (elapsed > s->longest) s->longest = elapsed;
    if (elapsed >= 10000) ++s->stalls;
    return true;
}

void sdTask(void *arg)
{
    (void)arg;
    pipeline_register(SD_EVENT);
    unsigned n = 0, bytes = 0;
    for (;;) {
        Window *c = get(&verified);
        if (c) {
            if (c->offset != job.done + bytes ||
                (n && c->dest != pool.batch[0]->dest + bytes)) fail();
            pool.batch[n++] = c;
            bytes += c->bytes;
            if (job.lba && !job.stop && bytes + job.chunk <= writeKiB * 1024 &&
                (!job.scratchSpan || (c->offset + c->bytes) % job.scratchSpan) &&
                c->dest + job.chunk < pool.data + job.slots * job.chunk &&
                c->offset + c->bytes < job.size)
                continue;
        }
        if (n && !job.fatal) {
            if (job.lba && !writeBatch(pool.batch[0], bytes)) {
                fail();
            } else {
                if (job.lba == SCRATCH_LBA)
                    for (unsigned i = 0; i < n; ++i) {
                        Window *item = pool.batch[i];
                        scratch_proof(item, job.scratchSpan ? item->offset % job.scratchSpan : item->offset);
                    }
                job.done += bytes;
                stats.bytes += bytes;
                if (job.progress)
                    progress_advance(job.progress, job.done);
            }
        }
        for (unsigned i = 0; i < n; ++i) put(&available, pool.batch[i]);
        n = bytes = 0;
        if (!c) xTaskNotifyGive(manager);
    }
}

bool pipeline_run(unsigned slot, uint64_t size, unsigned chunk, uint32_t lba,
                  TransferProgress *progress)
{
    if (!rxWorker || !size || chunk < 8192 || chunk > PIPE_BYTES || chunk % SECTOR ||
        !inflight || inflight > MAX_LEAD || !writeKiB || writeKiB > MAX_WRITE / 1024 ||
        slot >= PROJECT_SLOTS || (progress && !lba) || hw.quarantined)
        return false;
    unsigned scratchBytes = (FAT_LBA - SCRATCH_LBA) * SECTOR;
    if (!progress && lba && (lba != SCRATCH_LBA || (size > scratchBytes &&
            (perf.scratch != 2 || size > (1024U << 20) || size % chunk))))
        return false;
    manager = xTaskGetCurrentTaskHandle();
    job.size = size;
    job.chunk = chunk;
    job.slots = stats.capacity = POOL_BYTES / chunk;
    job.lba = lba;
    job.scratchSpan = lba == SCRATCH_LBA && size > scratchBytes ? scratchBytes / chunk * chunk : 0;
    job.progress = progress;
    job.slot = slot;
    job.done = 0;
    job.fatal = false;
    uint64_t retryAt = UINT64_MAX;
    for (;;) {
        /* The stop marker guarantees exclusive ownership. Rebuild the FIFO
         * in address order, even after a failed proof returned slots early. */
        while (uxQueueMessagesWaiting(available.handle)) (void)get(&available);
        for (unsigned i = 0; i < job.slots; ++i) {
            pool.buffers[i].dest = pool.data + i * chunk;
            put(&available, &pool.buffers[i]);
        }
        job.stop = false;
        cpuSample(true);
        uint64_t start = microseconds();
        xTaskNotifyGive(rxWorker);
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
        stats.elapsed += microseconds() - start;
        cpuSample(false);
        if (uxQueueMessagesWaiting(available.handle) != job.slots || job.fatal || hw.quarantined)
            return false;
        if (!job.stop)
            return job.done == size;
        if (job.done == retryAt)
            return false;
        retryAt = job.done;
        ++stats.retries;
        ++perf.retries;
    }
}
