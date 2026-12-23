/* The single-packet and fragmented paths have independent qualification.
 * Network tests run before any window is requested, outside RX timing. */
#include <string.h>
#include <mbedtls/sha256.h>
#include "accelerator.h"
#include "ethernet.h"
#include "update.h"
#ifdef NETBOOT_RTOS
#include "pipeline.h"
#endif

_Static_assert(TRANSFER_CAPACITY == CAPACITY, "SA3UL buffer size");
static bool enabled = true, active, allowLarge;
static StreamMode validated = STREAM_COUNT;
#ifdef NETBOOT_RTOS
static bool wholeFile, streamChecked;
static bool trial(StreamMode mode, unsigned size, unsigned tail);
#endif

void accelerator_toggle(void)
{
    enabled = !enabled;
    progress_write(enabled ? "@INFO SA3UL auto\r\n" : "@INFO Software SHA-256 only\r\n");
}

/* A full window may only run after the previous SD write has released
 * the other buffer. The authenticated bytes always come from the source. */
static uint8_t *other_buffer(uint8_t *data)
{
    return transfer_buffer(data == transfer_buffer(0) ? 1 : 0);
}

static bool one_shot(uint8_t *data, uint8_t *scratch, uint32_t bytes, uint8_t digest[32])
{
    unsigned capacity = CAPACITY;
#ifdef NETBOOT_RTOS
    if (data == readbackBuffer(0) && scratch == readbackBuffer(1))
        capacity = SA3UL_PACKET_MAX;
#endif
    return bindBuffersSized(data, scratch, capacity) && startHash(bytes, bytes) && finishPacket(digest);
}

static bool known_window(uint8_t *data, uint8_t *output, unsigned bytes)
{
    uint8_t ref[32], got[32];
    memset(data, 0x31, bytes);
    memset(output, 0, bytes);
    return !mbedtls_sha256_ret(data, bytes, ref, 0) && one_shot(data, output, bytes, got) &&
           !memcmp(ref, got, 32) && !memcmp(data, output, bytes);
}

bool accelerator_open(void)
{
    active = false;
    if (enabled && probe()) {
        active = known_window(transfer_buffer(0), transfer_buffer(1), 8192) &&
                 known_window(transfer_buffer(1), transfer_buffer(0), CAPACITY);
#ifdef NETBOOT_RTOS
        if (active) active = known_window(readbackBuffer(0), hashOutput(), PIPE_BYTES);
#endif
        if (!active)
            report_log('W', "SA3UL window self-test failed");
#ifdef NETBOOT_RTOS
        /* The two DDR buffers are exclusively owned by the manager before
         * RX and after the writer drains. Test a non-sector-aligned file. */
        wholeFile = active && known_window(readbackBuffer(0), readbackBuffer(1), CAPACITY + 513);
        if (active && !wholeFile) {
            report_log('W', "SA3UL DDR readback self-test failed");
            readback_disable();
        }
        /* Qualify TX0 once per boot, before the pipeline owns any buffers.
         * The same TI descriptor passed the independent 4 GiB + 128 KiB
         * vector on J722S. Keep that 32-second test in diagnostics. */
        if (wholeFile && !streamChecked) {
            streamChecked = true;
            if (trial(STREAM_TI, 1024, 0) && trial(STREAM_TI, CAPACITY, 513)) {
                validated = STREAM_TI;
                allowLarge = true;
            } else {
                report_log('W', "SA3UL streaming self-test failed; using software for large files");
                if (!probe()) active = false;
            }
        }
#endif
    } else if (enabled) {
        report_log('W', "SA3UL unavailable: %s", hw.stage);
    }
    if (hw.quarantined) {
        report_log('E', "SA3UL DMA stopped: %s", hw.stage);
        return false;
    }
    if (!active)
        report_log('I', "SHA-256: software");
#ifdef NETBOOT_RTOS
    else if (wholeFile)
        report_log('I', "SHA-256: SA3UL windows and whole SD files, %s",
                   validated == STREAM_COUNT ? "software streaming" :
                   allowLarge ? "64-bit SA3UL streaming" : "SA3UL streaming below 4 GiB");
#endif
    else if (validated == STREAM_COUNT)
        report_log('I', "SHA-256: SA3UL windows, software SD verification");
    else
        report_log('I', "SHA-256: SA3UL windows and validated SD streaming");
    return true;
}

void accelerator_close(void)
{
    active = false;
    closeAccelerator();
}

#ifdef NETBOOT_RTOS
bool shaBench(void)
{
    uint8_t mac[6], ref[32], got[32];
    uint8_t *data = readbackBuffer(0);
    report_begin("Starting Ethernet and SA3UL");
    bool ok = ethernet_open(mac) && accelerator_open() && active && wholeFile;
    report_end();
    static const struct { unsigned bytes; const char *name; } sizes[] = {
        {42*1024,"42 KiB"}, {84*1024,"84 KiB"}, {126*1024,"126 KiB"}, {CAPACITY,"128 KiB"},
        {1<<20,"1 MiB"}, {2<<20,"2 MiB"}, {3<<20,"3 MiB"}, {SA3UL_PACKET_MAX,"4 MiB - 1 B"}
    };
    report_begin("DDR SA3UL (64 verified packets per size)");
    for (unsigned i = 0; ok && i < sizeof(sizes)/sizeof(*sizes); ++i) {
        unsigned bytes = sizes[i].bytes;
        uint8_t *output = bytes > CAPACITY ? readbackBuffer(1) : hashOutput();
        memset(data, 0x51 + i, bytes);
        ok = !mbedtls_sha256_ret(data, bytes, ref, 0);
        uint64_t start = microseconds();
        for (unsigned j = 0; ok && j < 64; ++j)
            ok = one_shot(data, output, bytes, got) && !memcmp(ref, got, 32);
        if (ok) report_rate(sizes[i].name, 64 * bytes, microseconds() - start);
    }
    if (!ok) report_log('E', "Hardware SHA-256 benchmark failed");
    report_end();
    accelerator_close();
    ethernet_close();
    return ok;
}
#endif

bool accelerate_window(uint32_t bytes)
{
    return active && bytes >= 8192 && bytes <= CAPACITY;
}

bool window_digest(uint8_t *data, uint32_t bytes, uint8_t digest[32])
{
    return window_digest_to(data, other_buffer(data), bytes, digest);
}

bool window_digest_to(uint8_t *data, uint8_t *scratch, uint32_t bytes, uint8_t digest[32])
{
    if (!accelerate_window(bytes))
        return !hw.quarantined && !mbedtls_sha256_ret(data, bytes, digest, 0);
    if (one_shot(data, scratch, bytes, digest)) {
        ++perf.hw_windows;
        return true;
    }
    /* A rejected result is never accepted. A fresh software hash over the
     * original data is safe only with both descriptors back and rings idle. */
    active = false;
    if (hw.quarantined)
        return false;
    ++perf.fallbacks;
    return !mbedtls_sha256_ret(data, bytes, digest, 0);
}

void readback_disable(void)
{
    abandonStream();
#ifdef NETBOOT_RTOS
    wholeFile = false;
#endif
    validated = STREAM_COUNT;
    allowLarge = false;
    if (hw.retry || hw.quarantined)
        active = false;
}

#ifdef NETBOOT_RTOS
bool readback_whole(uint64_t bytes)
{
    return active && wholeFile && bytes >= 8192 && bytes <= SA3UL_PACKET_MAX;
}

bool readback_digest(uint32_t bytes, uint8_t digest[32])
{
    uint32_t t = stamp();
    bool ok = readback_whole(bytes) && one_shot(readbackBuffer(0), readbackBuffer(1), bytes, digest);
    charge(&perf.hash, t);
    return ok;
}
#endif

bool accelerate_readback(uint64_t bytes)
{
#ifdef NETBOOT_RTOS
    if (readback_whole(bytes)) return true;
#endif
    return active && validated != STREAM_COUNT && bytes > CAPACITY &&
           (bytes <= UINT32_MAX || allowLarge);
}

/* The other buffer is busy receiving the next SD read. Use the same
 * in-place mapping and extent for qualification and for installation. */
static uint8_t *stream_data(unsigned i)
{
#ifdef NETBOOT_RTOS
    return streamBuffer(i);
#else
    return transfer_buffer(i);
#endif
}

static bool bind_stream(uint8_t *data, uint32_t bytes)
{
#ifdef NETBOOT_RTOS
    _Static_assert(STREAM_CHUNK <= (unsigned)SA3UL_PACKET_MAX && STREAM_CHUNK <= STREAM_BYTES &&
                   STREAM_CHUNK % 512 == 0,
                   "stream chunk exceeds DMA packet or DDR buffer");
    return stream_dma(data, bytes) && bindBuffersSized(data, data, STREAM_CHUNK);
#else
    return bindBuffers(data, data);
#endif
}

bool readback_submit(uint8_t *data, uint64_t total, uint32_t bytes, bool first)
{
    uint32_t t = stamp();
    bool ok = bind_stream(data, bytes) &&
              (first ? startStream(total, bytes, validated) : continueHash(bytes));
    charge(&perf.hash, t);
    return ok;
}

bool readback_collect(uint8_t digest[32])
{
    uint32_t t = stamp();
    bool ok = finishPacket(digest);
    charge(&perf.hash, t);
    return ok;
}

static bool trial(StreamMode mode, unsigned size, unsigned tail)
{
    uint8_t ref[32], digest[32];
    mbedtls_sha256_context sw;
    mbedtls_sha256_init(&sw);
    bool ok = probe() && !mbedtls_sha256_starts_ret(&sw, 0);
    for (unsigned i = 0; ok && i < (tail ? 3 : 2); ++i) {
        unsigned n = i < 2 ? size : tail;
        uint8_t *data = stream_data(i & 1);
        memset(data, 0x31 + i, n);
        ok = !mbedtls_sha256_update_ret(&sw, data, n) && bind_stream(data, n) &&
             (i ? continueHash(n) : startStream(2 * size + tail, n, mode)) &&
             finishPacket(digest);
        for (unsigned j = 0; ok && j < n; ++j)
            ok = data[j] == 0x31 + i;
    }
    if (ok)
        ok = !mbedtls_sha256_finish_ret(&sw, ref) && !memcmp(ref, digest, 32);
    mbedtls_sha256_free(&sw);
    if (!ok)
        abandonStream();
    return ok;
}

static bool long_trial(StreamMode mode)
{
    /* Same independently computed vector as r5-sha256's large test. */
    static const uint8_t expected[32] = {
        0x14,0xa0,0xb1,0x27,0x5d,0xfc,0xef,0x55,0xd7,0x7f,0x3a,0xe8,0x24,0xce,0xcf,0x26,
        0x51,0x54,0xf7,0xc0,0x2f,0x17,0x03,0x4e,0x93,0x37,0x75,0xc5,0x9f,0x73,0x6a,0x36
    };
    uint8_t digest[32];
    const uint64_t total = (1ULL << 32) + CAPACITY;
    memset(stream_data(0), 'a', CAPACITY);
    memset(stream_data(1), 'a', CAPACITY);
    for (uint64_t pos = 0; pos < total; pos += CAPACITY) {
        uint8_t *data = stream_data((pos / CAPACITY) & 1U);
        if (!bind_stream(data, CAPACITY) ||
            !(pos ? continueHash(CAPACITY) : startStream(total, CAPACITY, mode)) ||
            !finishPacket(digest))
            return false;
    }
    return !memcmp(digest, expected, 32);
}

void accelerator_validate(bool large)
{
#ifdef NETBOOT_RTOS
    streamChecked = true; /* Respect an explicit diagnostic result until reset. */
#endif
    readback_disable();
    progress_write("@TASK SA3UL in-place verification tests (RAM only):\r\n");
    for (StreamMode mode = STREAM_TI; mode < STREAM_COUNT; ++mode) {
        if (!probe())
            break;
        bool ok = trial(mode, 1024, 0) && trial(mode, CAPACITY, 513);
        progress_write(ok ? "-{I} Passed " : "-{W} Failed ");
        progress_write(streamName(mode));
        progress_write("\r\n");
        if (ok) {
            validated = mode;
            break;
        }
    }
    if (large && validated != STREAM_COUNT) {
        progress_write("-{I} Checking 4 GiB + 128 KiB stream\r\n");
        allowLarge = long_trial(validated);
        if (!allowLarge)
            readback_disable();
    }
    accelerator_close();
    if (hw.quarantined || validated == STREAM_COUNT)
        progress_write("-{W} Hardware SD verification disabled for fragmented messages\r\n");
    else {
        enabled = true;
        progress_write(allowLarge ? "-{I} SD streaming enabled including large files until reset\r\n" :
                                        "-{I} SD streaming enabled below 4 GiB until reset\r\n");
    }
    progress_write("-COMPLETE\r\n\r\n");
}
