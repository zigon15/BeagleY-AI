#include <mbedtls/sha256.h>
#include "lab.h"

StreamMode streamMode = STREAM_TI;

static bool trial(StreamMode mode, const uint32_t *parts, unsigned count)
{
    uint64_t size = 0;
    for (unsigned i = 0; i < count; ++i)
        size += parts[i];
    mbedtls_sha256_context sw;
    mbedtls_sha256_init(&sw);
    bool ok = !mbedtls_sha256_starts_ret(&sw, 0);
    uint8_t digest[DIGEST], expected[DIGEST];
    unsigned i = 0;
    for (; ok && i < count; ++i) {
        uint32_t n = parts[i];
        memset(input, 0x31 + i, n);
        memset(output, 0xa5, n);
        if (mbedtls_sha256_update_ret(&sw, input, n) ||
            !(i ? continueHash(n) : startStream(size, n, mode)) || !finishPacket(digest)) {
            ok = false;
            break;
        }
        if (memcmp(input, output, n)) {
            stopAccelerator();
            hw.stage = "fragment payload changed";
            hw.quarantined = true;
            ok = false;
            break;
        }
    }
    const char *failure = hw.stage;
    if (ok) {
        ok = !mbedtls_sha256_finish_ret(&sw, expected) && !memcmp(expected, digest, DIGEST);
        if (!ok) {
            /* Some descriptors complete cleanly but hash each packet independently. */
            failure = !mbedtls_sha256_ret(input, parts[count - 1], expected, 0) &&
                      !memcmp(expected, digest, DIGEST) ? "final packet only" : "digest mismatch";
        }
    }
    mbedtls_sha256_free(&sw);
    if (!ok)
        abandonStream();
    print("-{%c} %-14s %6u bytes %u/%u packets  E/P=%x/%x  %s\r\n", ok ? 'I' : 'E',
          streamName(mode), (unsigned)size, i, count,
          trace.completed ? packetError(&trace.rx) : 0, trace.completed ? psFlags(&trace.rx) : 0,
          ok ? "PASS" : failure);
    return ok;
}

bool fragmentTests(void)
{
    static const uint32_t small[] = {1024, 1024}, equal[] = {32768, 32768, 32768};
    static const uint32_t extended[] = {CAPACITY, CAPACITY, 513};
    StreamMode selected = STREAM_COUNT;
    print("-{I} MCU+ fragments: completed/total, E/P=packet error/PS flags\r\n"
          "-{I} Checking small, equal-sized and 128 KiB fragments with a 513-byte tail\r\n");
    for (StreamMode mode = STREAM_TI; mode < STREAM_COUNT; ++mode) {
        if (cancelled()) {
            print("-{W} Fragment trials cancelled\r\n");
            return true;
        }
        if (!probe())
            break;
        bool a = trial(mode, small, 2);
        if (!probe()) break;
        bool b = trial(mode, equal, 3);
        if (!probe()) break;
        bool c = trial(mode, extended, 3);
        if (a && b && c && selected == STREAM_COUNT)
            selected = mode;
    }
    if (selected == STREAM_COUNT || !probe())
        return false;
    streamMode = selected;
    print("-{I} Selected %s for stream and large until reset\r\n", streamName(streamMode));
    return true;
}
