#ifndef NETBOOT_PROGRESS_H
#define NETBOOT_PROGRESS_H

#include <stdint.h>

/* One network installation, with at most one file in flight. */
typedef struct {
    uint64_t bytes, size;
    uint32_t elapsed_ms, chunk;
    const char *file;
    uint32_t started, filled;
} TransferProgress;

/* Stage timings overlap during DMA. The wall clock is the installation time. */
typedef struct {
    uint64_t wait, udp, hmac, copy, hash, write, read, verify, retry, elapsed, overlap;
    uint32_t packets, duplicates, rejected, retries, missing, overlap_packets;
    uint64_t verified, written, read_bytes, overlap_hash;
    uint32_t chunks, bad_chunks;
} Metrics;

extern Metrics perf;
void save_metrics(void);
void report_metrics(void);
void report_rate(const char *label, uint64_t bytes, uint64_t usec);
void report_geometry(unsigned packets, unsigned block);

void progress_begin(TransferProgress *p, const char *project, const char *file, uint64_t size);
void progress_written(TransferProgress *p, uint64_t done);
void progress_summary(const TransferProgress *p);
void progress_write(const char *text);

#endif
