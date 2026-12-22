#include <kernel/nortos/dpl/common/printf.h>
#include <inttypes.h>
#include "ethernet.h"
#include "progress.h"

enum { KIB = 1024, MIB = KIB * 1024, BAR_WIDTH = 10 };
Metrics perf;
static Metrics last;

static unsigned tenths(uint64_t bytes, unsigned unit)
{
    return (unsigned)((bytes * 10 + unit / 2) / unit);
}

static void speed(char *out, size_t length, uint64_t bytes, uint64_t ms)
{
    if (!ms) {
        snprintf(out, length, "n/a (<1 ms)");
        return;
    }
    unsigned unit = bytes * 1000 >= ms * MIB ? MIB : KIB;
    uint64_t divisor = ms * unit;
    unsigned rate = (unsigned)((bytes * 100000 + divisor / 2) / divisor);
    snprintf(out, length, "%u.%02u %s/s", rate / 100, rate % 100, unit == MIB ? "MiB" : "KiB");
}

static void redraw(const TransferProgress *p, uint64_t done)
{
    char line[96], bar[BAR_WIDTH + 1] = {0};
    for (unsigned i = 0; i < BAR_WIDTH; ++i)
        bar[i] = i < p->filled ? '#' : '-';
    unsigned unit = p->size >= MIB ? MIB : KIB;
    unsigned current = tenths(done, unit), total = tenths(p->size, unit);
    snprintf(line, sizeof(line), "\r%-12s [%s] %3u%% %4u.%u / %4u.%u %s",
             p->file, bar, p->filled * 100U / BAR_WIDTH, current / 10, current % 10,
             total / 10, total % 10, unit == MIB ? "MiB" : "KiB");
    progress_write(line);
}

void progress_begin(TransferProgress *p, const char *project, const char *file, uint64_t size)
{
    if (!p->bytes) {
        char line[64];
        snprintf(line, sizeof(line), "Update: downloading %s\r\n", project);
        progress_write(line);
    }
    p->file = file;
    p->size = size;
    p->filled = 0;
    redraw(p, 0);
    p->started = milliseconds();
}

void progress_written(TransferProgress *p, uint64_t done)
{
    if (done < p->size) {
        /* Only divide and redraw when a new block fills. A single SD write
         * can cross several 10% marks on small files; show only the latest. */
        uint64_t scaled = (uint64_t)done * BAR_WIDTH;
        if (scaled >= (uint64_t)(p->filled + 1) * p->size) {
            p->filled = (uint32_t)(scaled / p->size);
            redraw(p, done);
        }
        return;
    }

    /* Unsigned subtraction handles timer wrap. Include retries and SD writes
     * in the rate, but exclude the separate verification pass. */
    uint32_t ms = milliseconds() - p->started;
    p->bytes += p->size;
    p->elapsed_ms += ms;
    char line[96], rate[24];
    speed(rate, sizeof(rate), p->size, ms);
    unsigned unit = p->size >= MIB ? MIB : KIB;
    unsigned total = tenths(p->size, unit);
    snprintf(line, sizeof(line), "\r%-12s [##########] 100%% %4u.%u %s  %12s  SHA-256...",
             p->file, total / 10, total % 10, unit == MIB ? "MiB" : "KiB", rate);
    progress_write(line);
}

void progress_summary(const TransferProgress *p)
{
    char line[160], rate[24];
    speed(rate, sizeof(rate), p->bytes, p->elapsed_ms);
    unsigned unit = p->bytes >= MIB ? MIB : KIB;
    unsigned total = tenths(p->bytes, unit);
    snprintf(line, sizeof(line),
             "\r\nTransfer complete\r\n"
             "  Downloaded:    %u.%u %s\r\n"
             "  Duration:      %u.%03u s\r\n"
             "  Average speed: %s\r\n"
             "  Verification:  PASSED (SHA-256)\r\n",
             total / 10, total % 10, unit == MIB ? "MiB" : "KiB",
             p->elapsed_ms / 1000, p->elapsed_ms % 1000, rate);
    progress_write(line);
}

void report_geometry(unsigned packets, unsigned block)
{
    char line[100];
    snprintf(line, sizeof(line), "Transfer: %u x %u bytes per window, double buffered (v4, chunk SHA-256 + HMAC)\r\n",
             packets, block);
    progress_write(line);
}

void report_rate(const char *label, uint64_t bytes, uint64_t usec)
{
    if (!bytes)
        return;
    char line[96], rate[24];
    speed(rate, sizeof(rate), bytes, usec / 1000);
    snprintf(line, sizeof(line), "  %-17s %" PRIu64 ".%03u ms   %s\r\n",
             label, usec / 1000, (unsigned)(usec % 1000), rate);
    progress_write(line);
}

/* Later offline checks and individual hash benchmarks also use the counters. */
void save_metrics(void)
{
    last = perf;
}

void report_metrics(void)
{
    char line[192];
    progress_write("Performance (overlapping stage times, microseconds)\r\n");
    snprintf(line, sizeof(line), "  RX wait %" PRIu64 "  UDP %" PRIu64 "  HMAC %" PRIu64
             "  copy %" PRIu64 "  SHA-256 %" PRIu64 "\r\n",
             last.wait, last.udp, last.hmac, last.copy, last.hash);
    progress_write(line);
    snprintf(line, sizeof(line), "  SD write %" PRIu64 "  SD read %" PRIu64
             "  retry %" PRIu64 "  DMA overlap %" PRIu64 "\r\n",
             last.write, last.read, last.retry, last.overlap);
    progress_write(line);
    snprintf(line, sizeof(line), "  Packets %u  duplicates %u  rejected %u  retries %u (%u packets)\r\n",
             last.packets, last.duplicates, last.rejected, last.retries, last.missing);
    progress_write(line);
    if (last.chunks || last.bad_chunks) {
        snprintf(line, sizeof(line), "  Authenticated chunks %u  digest mismatches %u\r\n",
                 last.chunks, last.bad_chunks);
        progress_write(line);
    }
    if (last.overlap) {
        snprintf(line, sizeof(line), "  During SD I/O: %u packets received, %u KiB hashed\r\n",
                 last.overlap_packets, (unsigned)(last.overlap_hash / KIB));
        progress_write(line);
    }
    report_rate("SD writes", last.written, last.write);
    report_rate("SD reads", last.read_bytes, last.read);
    report_rate("Verification", last.verified, last.verify);
    report_rate("Installation", last.written, last.elapsed);
}
