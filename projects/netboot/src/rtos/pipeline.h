#pragma once
#include "progress.h"
#include <stdbool.h>

#ifdef NETBOOT_RX_LAB
#include "rx-profile.h"
#else
#define RX_STAGE(stage) ((void)0)
#endif

enum { PIPE_BYTES = 64 * 1024, POOL_BYTES = 16 << 20, INPUTS = POOL_BYTES / 8192,
       MAX_LEAD = 64, MAX_TASKS = 10, MAX_WRITE = 1 << 20, READBACK_BYTES = 4 << 20,
       STREAM_BYTES = 4 << 20, STREAM_CHUNK = 3584 << 10 };
extern unsigned inflight, writeKiB, sampleMiB;
extern bool ddrReady;
bool memoryOpen(void);
void memoryReport(void);
void memoryBench(void);
bool pipeline_dma(const void *data, uint32_t bytes);
uint8_t *readbackBuffer(unsigned index);
uint8_t *streamBuffer(unsigned index);
bool stream_dma(const void *data, uint32_t bytes);
uint8_t *hashOutput(void);
bool shaBench(void);
bool sd_verify_benchmark(void);
enum { RX_EVENT, SHA_EVENT, SD_EVENT, SOURCES };
typedef struct {
    uint8_t *dest;
    uint64_t offset;
    uint32_t op, bytes, packets, issued, outstanding, need[2], last;
    uint8_t digest[32];
    uint64_t sent[4];
    uint32_t first[4];
    unsigned bursts, waiting;
} Window;
typedef struct {
    uint32_t received, verified, writes, retries, peak, packets, highWater;
    uint32_t irq[SOURCES], timeouts[SOURCES], waits[SOURCES];
    uint64_t hashUs, writeUs, waitUs[SOURCES], bytes;
    uint64_t firstUs, maxFirstUs, maxGapUs, lastPacket, bufferUs, elapsed;
    uint64_t overlapUs[4];
    uint32_t responses, gaps, blocked, prefetched;
    unsigned burst, capacity, depth, maxDepth, leadPeak, backoffs;
    bool streaming;
    uint32_t histogram[32];
    uint64_t cpuTotal, runtime[MAX_TASKS];
    const char *names[MAX_TASKS];
    bool routed[SOURCES];
} PipelineStats;
extern PipelineStats stats;
extern bool useIrq;
extern bool largeBursts;
extern bool useStream;
bool pipeline_run(unsigned slot, uint64_t size, unsigned chunk, uint32_t lba,
                  TransferProgress *progress);
bool receive_windows(Window **windows, unsigned count);
bool network_sd_benchmark(void);
bool network_sd_loop(void);
bool scratch_benchmark(unsigned slot, uint64_t size, unsigned chunk);
void scratch_proof(const Window *w, uint32_t pos);
void cpuSample(bool start);
void cpuReport(void);
void pipeline_open(void);
void pipeline_close(void);
bool pipeline_rx_wait(void);
void pipeline_sha_wait(void);
void rtos_sd_wait(void);
void pipeline_init(void);
void pipeline_register(unsigned source);
void rxTask(void *arg);
void hashTask(void *arg);
void sdTask(void *arg);
void monitorTask(void *arg);
void requestMonitor(void);
void rtosPrintf(const char *format, ...);
