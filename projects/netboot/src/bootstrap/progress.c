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

static void speed(char *out, size_t length, uint64_t bytes, uint64_t us)
{
    if (!us) {
        snprintf(out, length, "n/a");
        return;
    }
    unsigned unit = bytes * 1000000 >= us * MIB ? MIB : KIB;
    /* Cancel 256 before multiplying: even a full MBR card fits in 64 bits. */
    uint64_t divisor = us * (unit / 256);
    unsigned rate = (unsigned)((bytes * (100000000 / 256) + divisor / 2) / divisor);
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
    speed(rate, sizeof(rate), p->size, (uint64_t)ms * 1000);
    unsigned unit = p->size >= MIB ? MIB : KIB;
    unsigned total = tenths(p->size, unit);
    snprintf(line, sizeof(line), "\r%-12s [##########] 100%% %4u.%u %s  %12s  SHA-256...",
             p->file, total / 10, total % 10, unit == MIB ? "MiB" : "KiB", rate);
    progress_write(line);
}

void progress_summary(const TransferProgress *p)
{
    char line[160], rate[24];
    speed(rate, sizeof(rate), p->bytes, (uint64_t)p->elapsed_ms * 1000);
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

void report_geometry(unsigned packets, unsigned block, unsigned credit)
{
    char line[128];
    snprintf(line, sizeof(line), "@INFO Transfer: %u x %u bytes per window, up to %u in flight (v4, SHA-256 + HMAC)\r\n",
             packets, block, packets < credit ? packets : credit);
    progress_write(line);
}

void report_rate(const char *label, uint64_t bytes, uint64_t usec)
{
    if (!bytes)
        return;
    char line[96], rate[24];
    speed(rate, sizeof(rate), bytes, usec);
    snprintf(line, sizeof(line), "-{I} %-17s %" PRIu64 ".%03u ms   %s\r\n",
             label, usec / 1000, (unsigned)(usec % 1000), rate);
    progress_write(line);
}

/* Later offline checks and individual hash benchmarks also use the counters. */
void save_metrics(void)
{
    last = perf;
    perf.mhz = 0;
}

static uint64_t us(uint64_t cycles)
{
    return (cycles + last.mhz / 2) / last.mhz;
}

static void report_profile(void)
{
    char line[192];
    snprintf(line, sizeof(line), "-{I} R5F %u MHz  empty polls %" PRIu64 " (%" PRIu64 " us)"
             "  UDP %" PRIu64 "  HMAC %" PRIu64 "  copy %" PRIu64 "  SHA-256 %" PRIu64 "\r\n",
             last.mhz, last.empty_polls, us(last.idle), us(last.udp), us(last.hmac), us(last.copy), us(last.hash));
    progress_write(line);
    snprintf(line, sizeof(line), "-{I} Data requests %" PRIu64 "  TX %" PRIu64
             "  TX DMA wait %" PRIu64 " (included)  prefix/timeout checks %" PRIu64 "\r\n",
             last.requests, us(last.tx), us(last.tx_wait), us(last.loop));
    progress_write(line);
    if (last.rx_bytes) {
        /* RX only: no SD overlap. All data requests, including retries, are
         * inside the sample. Keep the remainder visible even for clock skew. */
        uint64_t measured = us(last.idle + last.udp + last.hmac + last.copy + last.hash + last.tx + last.loop);
        snprintf(line, sizeof(line), "-{I} RX wall %" PRIu64 "  measured %" PRIu64
                 "  remaining (control and profiling) %" PRId64 "\r\n",
                 last.rx_usec, measured, (int64_t)last.rx_usec - (int64_t)measured);
        progress_write(line);
    }
}

void report_metrics(void)
{
    char line[192];
    progress_write("@INFO Performance (microseconds, SD and CPU times overlap):\r\n");
    report_rate("Authenticated RX", last.rx_bytes, last.rx_usec);
    if (last.mhz)
        report_profile();
    else
        progress_write("-{I} Cycle profiling off\r\n");
    snprintf(line, sizeof(line), "-{I} Packets %u  duplicates %u  rejected %u  retries %u (%u packets)  retry span %" PRIu64 "\r\n",
             last.packets, last.duplicates, last.rejected, last.retries, last.missing, last.retry);
    progress_write(line);
    if (last.chunks || last.bad_chunks) {
        snprintf(line, sizeof(line), "-{I} Authenticated chunks %u  digest mismatches %u\r\n",
                 last.chunks, last.bad_chunks);
        progress_write(line);
    }
    if (last.overlap_packets || last.overlap_hash) {
        snprintf(line, sizeof(line), "-{I} During SD I/O: %u packets received, %u KiB hashed, DMA overlap %" PRIu64 "\r\n",
                 last.overlap_packets, (unsigned)(last.overlap_hash / KIB), last.mhz ? us(last.overlap) : 0);
        progress_write(line);
    }
    report_rate("SD writes", last.written, last.write);
    report_rate("SD reads", last.read_bytes, last.read);
    report_rate("Verification", last.verified, last.verify);
    report_rate("Installation", last.written, last.elapsed);
    progress_write("-COMPLETE\r\n\r\n");
}
