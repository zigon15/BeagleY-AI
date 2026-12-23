#ifndef NETBOOT_PROGRESS_H
#define NETBOOT_PROGRESS_H

#include <stdbool.h>
#include <stdint.h>

/* One network installation, with at most one file in flight. */
typedef struct {
    uint64_t bytes, size;
    uint32_t elapsed_ms, chunk;
    const char *file;
    uint32_t started, last_draw, percent, width;
    bool hardware;
} TransferProgress;

typedef struct {
    uint64_t bytes, usec, longest;
    uint32_t calls, stalls;
} WriteStats;

/* Short intervals are accumulated in CPU cycles, converted once at reporting.
 * SD I/O, retry and wall times use the independent 64-bit microsecond clock. */
typedef struct {
    uint64_t idle, udp, hmac, copy, hash, tx, tx_wait, loop, overlap;
    uint64_t empty_polls, requests, rx_bytes, rx_usec;
    uint32_t mhz;
    uint64_t write, read, verify, retry, elapsed;
    WriteStats files[6];
    uint32_t packets, duplicates, rejected, retries, missing, overlap_packets;
    uint64_t verified, written, read_bytes, overlap_hash;
    uint32_t chunks, bad_chunks;
    uint32_t hw_windows, hw_files, fallbacks;
    uint64_t hw_verified;
#ifdef NETBOOT_RTOS
    uint32_t scratch;
#endif
} Metrics;

extern Metrics perf;
uint32_t profile_clock_mhz(void);
uint32_t cycle_count(void);

static inline uint32_t stamp(void)
{
    return perf.mhz ? cycle_count() : 0;
}

/* Each individual interval is much shorter than a 32-bit counter wrap. */
static inline void charge(uint64_t *total, uint32_t start)
{
    if (perf.mhz)
        *total += (uint32_t)(cycle_count() - start);
}
void save_metrics(void);
/* Only the manager opens reports, during sequential setup or diagnostics. */
void report_begin(const char *title);
void report_log(char level, const char *format, ...);
void report_end(void);
void report_metrics(void);
void report_rate(const char *label, uint64_t bytes, uint64_t usec);
void report_geometry(unsigned packets, unsigned block, unsigned credit);

void progress_begin(TransferProgress *p, const char *project, const char *file, uint64_t size);
void progress_verifying(TransferProgress *p, bool hardware);
void progress_advance(TransferProgress *p, uint64_t done);
void progress_summary(const TransferProgress *p);
void progress_write(const char *text);

#endif
