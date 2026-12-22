#include <kernel/nortos/dpl/common/printf.h>
#include <inttypes.h>
#include <string.h>
#include "ethernet.h"
#include "progress.h"

enum { KIB = 1024, MIB = KIB * 1024, BAR_WIDTH = 20, REDRAW_MS = 500 };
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

static void redraw(TransferProgress *p, uint64_t done, uint32_t ms)
{
    char line[128], bar[BAR_WIDTH + 1] = {0}, rate[24] = "", eta[24] = "";
    for (unsigned i = 0; i < BAR_WIDTH; ++i)
        bar[i] = i < p->percent * BAR_WIDTH / 100 ? '#' : '-';
    unsigned unit = p->size >= MIB ? MIB : KIB;
    unsigned current = tenths(done, unit), total = tenths(p->size, unit);
    if (done)
        speed(rate, sizeof(rate), done, (uint64_t)ms * 1000);
    if (done && done < p->size) {
        /* Split milliseconds before multiplying so even a full MBR card fits. */
        uint64_t left = p->size - done;
        uint64_t seconds = (left * (ms / 1000) + left * (ms % 1000) / 1000 + done - 1) / done;
        snprintf(eta, sizeof(eta), " ETA %um%02us", (unsigned)(seconds / 60), (unsigned)(seconds % 60));
    }
    snprintf(line, sizeof(line), "\r%-12s [%s] %3u%% %u.%u/%u.%u %s%s%s%s",
             p->file ? p->file : "SHA-256", bar, p->percent, current / 10, current % 10,
             total / 10, total % 10, unit == MIB ? "MiB" : "KiB", done ? " " : "", rate, eta);
    /* Erase a previous ETA or longer rate on plain serial terminals. */
    unsigned width = strlen(line);
    for (unsigned i = width; i < p->width; ++i)
        line[i] = ' ';
    line[width < p->width ? p->width : width] = '\0';
    p->width = width;
    progress_write(line);
}

static void start_phase(TransferProgress *p, const char *file)
{
    p->file = file; /* NULL denotes the separate SD readback pass. */
    p->percent = p->width = 0;
    redraw(p, 0, 0);
    p->last_draw = p->started = milliseconds();
}

void progress_begin(TransferProgress *p, const char *project, const char *file, uint64_t size)
{
    if (!p->bytes) {
        char line[64];
        snprintf(line, sizeof(line), "Update: downloading %s\r\n", project);
        progress_write(line);
    }
    p->size = size;
    start_phase(p, file);
}

void progress_verifying(TransferProgress *p)
{
    progress_write("\r\n");
    start_phase(p, NULL);
}

void progress_advance(TransferProgress *p, uint64_t done)
{
    /* Gate on both a whole percentage point and time. Never replay skipped
     * updates, and always show the end of a phase, even for tiny files. */
    uint64_t scaled = done * 100;
    if (scaled < (p->percent + 1) * p->size)
        return;
    uint32_t now = milliseconds();
    if (done < p->size && now - p->last_draw < REDRAW_MS)
        return;
    p->last_draw = now;
    p->percent = (unsigned)(scaled / p->size);
    uint32_t ms = now - p->started;
    redraw(p, done, ms);
    if (done == p->size && p->file) {
        p->bytes += p->size;
        p->elapsed_ms += ms;
    }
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
    static const char *const names[] = {"tiboot3.bin", "tispl.bin", "u-boot.img", "boot.img", "rootfs.ext4"};
    uint64_t physical = 0;
    for (unsigned i = 0; i < sizeof(names) / sizeof(names[0]); ++i) {
        const WriteStats *s = &last.files[i];
        if (!s->calls)
            continue;
        physical += s->bytes;
        char rate[24];
        speed(rate, sizeof(rate), s->bytes, s->usec);
        snprintf(line, sizeof(line), "-{I} SD write %s: %" PRIu64 " bytes in %" PRIu64 " us (%s),"
                 " %u calls, max %" PRIu64 " us, %u >=10 ms\r\n",
                 names[i], s->bytes, s->usec, rate, s->calls, s->longest, s->stalls);
        progress_write(line);
    }
    report_rate("SD writes", physical, last.write);
    report_rate("SD reads", last.read_bytes, last.read);
    report_rate("Verification", last.verified, last.verify);
    report_rate("Installation", last.written, last.elapsed);
    progress_write("-COMPLETE\r\n\r\n");
}
