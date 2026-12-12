#ifndef NETBOOT_PROGRESS_H
#define NETBOOT_PROGRESS_H

#include <stdint.h>

/* One network installation, with at most one file in flight. */
typedef struct {
    uint32_t bytes, elapsed_ms, chunk, protocol;
    const char *file;
    uint32_t size, started, filled;
} TransferProgress;

/* Stage timings overlap during DMA. The wall clock is the installation time. */
typedef struct {
    uint32_t wait, udp, hmac, copy, hash, write, read, verify, retry, elapsed;
    uint32_t packets, duplicates, rejected, retries, missing, overlap, verified;
    uint32_t written, read_bytes, overlap_hash, overlap_packets;
    uint32_t chunks, bad_chunks;
} Metrics;

extern Metrics perf;
void save_metrics(void);
void report_metrics(void);
void report_rate(const char *label, uint32_t bytes, uint32_t usec);
void report_geometry(unsigned protocol, unsigned packets, unsigned block);

void progress_begin(TransferProgress *p, const char *project, const char *file, uint32_t size);
void progress_written(TransferProgress *p, uint32_t done);
void progress_summary(const TransferProgress *p);
void progress_write(const char *text);

#endif
