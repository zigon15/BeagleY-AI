#include <string.h>
#include <mbedtls/sha256.h>
#include "lab.h"

static const unsigned sizes[] = {1, 8, 16, 32, 42, 64, 84, 128};
static const char end[] = "-COMPLETE\r\n\r\n";
static const char *const layouts[] = {"current", "MCU+", "Linux"};
static const char abcDigest[] = "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad";

static void reportRead(RegisterRead reg)
{
    switch (reg.state) {
    case REG_OK: print("0x%08x", reg.value); break;
    case REG_ABORT: print("read aborted (DFSR status=0x%x)", reg.fault); break;
    case REG_ALL_ONES: print("0xffffffff (invalid readback)"); break;
    case REG_RESERVED: print("0x%08x (reserved bits set)", reg.value); break;
    case REG_UNREAD: print("not read"); break;
    }
}

static void credentials(unsigned ring, RegisterRead reg)
{
    print("-{%c} Ring %u CRED=", reg.state == REG_OK ? 'I' : 'W', ring);
    reportRead(reg);
    if (reg.state == REG_OK)
        print(" secure=%u PRIV=%u PRIVID=%u\r\n",
              (reg.value >> 26) & 1U, (reg.value >> 24) & 3U, (reg.value >> 16) & 255U);
    else
        print("\r\n");
}

static void cacheStatus(void)
{
    print("-{I} Shared context cache: CTRL=");
    reportRead(hw.cacheCtrl);
    print(" misses=");
    reportRead(hw.cacheMiss);
    print("\r\n");
    print("-{I} Shared cache SC_ID=");
    reportRead(hw.cacheId);
    if (hw.cacheId.state == REG_OK) {
        unsigned v = hw.cacheId.value;
        print(" ID=%u done=%u error=%u", v & 65535U, v >> 31, (v >> 28) & 7U);
    }
    print("\r\n");
}

static void resourceStatus(void)
{
    credentials(TX_RING, hw.txCred);
    credentials(RX_RING, hw.rxCred);
    if (hw.ready || trace.submitted) {
        print("-{I} Diagnostic control: %s, PRIV=%u PRIVID=%u\r\n",
              hw.txCred.state == REG_OK ? "TX ring" : "WKUP default (unverified)",
              (hw.attributes >> 8) & 3U, hw.attributes >> 16);
        print("-{I} Hash contexts: PRIV=0 PRIVID=0, explicit RX flow %u\r\n", RX_FLOW);
        print("-{%c} TISCI allocation (bits 0..7: CH27/20/21 rings83/134/135 flows35/36): queried=%02x assigned=%02x\r\n",
              hw.assigned == 0xff ? 'I' : 'W', hw.queried, hw.assigned);
        if (hw.defaultRxRc)
            print("-{W} Default RX flow %u unavailable (rc=%d)\r\n", BULK_FLOW, hw.defaultRxRc);
        print("-{I} Context IDs available: %u/%u\r\n",
              (unsigned)__builtin_popcount(availableContexts()), CONTEXTS);
    }
}

static void status(void)
{
    print("-{I} SA3UL %s, status=0x%08x, rc=%d\r\n"
          "-{I} TX/RX completions %u/%u\r\n", hw.stage, hw.engines, hw.rc, hw.tx, hw.rx);
    if (hw.txCred.state != REG_UNREAD || hw.rxCred.state != REG_UNREAD)
        resourceStatus();
    if (hw.cacheCtrl.state != REG_UNREAD)
        cacheStatus();
    if (hw.mcuReserved)
        print("-{I} MCU context slots reserved. Reset to restore 128 KiB RX.\r\n");
    if (trace.completed) {
        const Packet *rx = &trace.rx;
        print("-{I} Last RX info=0x%08x flags=0x%08x bytes=%u flow=%u PS words=%u\r\n",
              rx->info, rx->flow, packetBytes(rx), flowId(rx), psWords(rx));
        print("-{%c} Last RX PKTERROR=0x%x PSFLAGS=0x%x\r\n",
              packetError(rx) || psFlags(rx) ? (hw.retry || hw.quarantined ? 'E' : 'W') : 'I',
              packetError(rx), psFlags(rx));
    }
    if (hw.quarantined)
        print("-{W} DMA stopped. Reset before using the buffers again.\r\n");
    else if (hw.retry)
        print("-{W} Packet rejected; DMA idle. Retry with probe or test.\r\n");
}

static void stats(void)
{
    print("-{I} DMA packets submitted=%llu rejected=%llu accepted bytes=%llu\r\n"
          "-{I} Hardware digests received=%llu Linux context reuses=%llu\r\n",
          (unsigned long long)hw.packets, (unsigned long long)hw.rejected,
          (unsigned long long)hw.bytes, (unsigned long long)hw.digests, (unsigned long long)hw.reuses);
}

static bool software(uint32_t bytes, uint8_t *digest)
{
    return mbedtls_sha256_ret(input, bytes, digest, 0) == 0;
}

static bool hardware(uint32_t bytes, uint8_t *digest)
{
    return startHash(bytes, bytes) && finishPacket(digest);
}

static void hex(char *out, const uint8_t *digest)
{
    static const char digits[] = "0123456789abcdef";
    for (unsigned i = 0; i < DIGEST; ++i) {
        out[2*i] = digits[digest[i] >> 4];
        out[2*i+1] = digits[digest[i] & 15];
    }
    out[2*DIGEST] = 0;
}

static void contextRow(const char *label, const Context *sc)
{
    const uint32_t *w = sc->word;
    unsigned i = authIndex(trace.layout);
    print("-{I} SC %s %08x %08x %08x %08x; auth %08x %08x %08x %08x\r\n"
          "-{I} SC %s owner=%u evict_done=%u auth length=%llu bits\r\n",
          label, w[0], w[1], w[2], w[3], w[i], w[i+1], w[i+2], w[i+3],
          label, w[3] >> 31, (w[3] >> 30) & 1U,
          ((unsigned long long)w[i+1] << 32) | w[i]);
}

static void contextReport(void)
{
    print("-{I} SC %s in %s at %08x; auth offset=%u, command length=%u bytes\r\n",
          layouts[trace.layout], trace.mcu ? "MCU" : "OCM", trace.tx.context,
          authIndex(trace.layout) * 4, trace.tx.ps[1] & 65535U);
    contextRow("initial", &trace.initial);
    if (!trace.completed)
        return;
    contextRow("returned", &trace.returned);
    unsigned changed = 0;
    for (unsigned i = 0; i < sizeof(Context) / sizeof(uint32_t); ++i) {
        if (trace.initial.word[i] == trace.returned.word[i])
            continue;
        if (changed++ < 8)
            print("-{I} SC byte +%u: %08x -> %08x\r\n",
                  4*i, trace.initial.word[i], trace.returned.word[i]);
    }
    print("-{I} SC changed words: %u%s\r\n", changed, changed > 8 ? " (first 8 shown)" : "");
}

/* Only print saved CPU copies. In particular, a timeout does not return
 * ownership of the live descriptors, context or data buffers to the CLI. */
static void dump(void)
{
    if (!trace.submitted) {
        print("-{I} No packet submitted\r\n");
        return;
    }
    const Packet *tx = &trace.tx, *rx = &trace.rx;
    const uint32_t *sc = trace.initial.word;
    print("-{I} TX header %08x %08x %08x %08x, buffer=%08x length=%u\r\n"
          "-{I} TX EPIB   %08x %08x %08x %08x\r\n"
          "-{I} TX PS     %08x %08x %08x %08x %08x\r\n",
          tx->info, tx->flow, tx->ret, tx->tags, (unsigned)tx->address, tx->length,
          tx->timestamp, tx->control, tx->context, tx->status,
          tx->ps[0], tx->ps[1], tx->ps[2], tx->ps[3], tx->ps[4]);
    contextReport();
    if (trace.reusable)
        print("-{I} Linux basic hash: message length=%u bits from command label\r\n",
              trace.tx.length * 8U);
    unsigned id = sc[3] & 65535U;
    if (trace.layout == LINUX_SHA)
        id = __builtin_bswap16((uint16_t)id);
    print("-{I} SC ID=%u TX ID=%u aligned128=%u secure=%u PRIV=%u PRIVID=%u\r\n",
          id, tx->control & 65535U, !(tx->context & 127U),
          sc[2] & 1U, (sc[2] >> 8) & 3U, (sc[2] >> 16) & 255U);
    if (!trace.completed) {
        print("-{W} No verified completion pair; RX unavailable\r\n");
        return;
    }
    print("-{I} RX EPIB   %08x %08x %08x %08x\r\n",
          rx->timestamp, rx->control, rx->context, rx->status);
    for (unsigned i = 0; i < psWords(rx) && i < 16; i += 4)
        print("-{I} RX PS[%u] %08x %08x %08x %08x\r\n",
              i, rx->ps[i], rx->ps[i+1], rx->ps[i+2], rx->ps[i+3]);
}

/* Report evidence from rejected packets separately from the success path.
 * A trailer matching the reference does not override a packet error. */
static void compareRejected(const char *expected)
{
    if (!trace.completed || hw.quarantined)
        return;
    unsigned bytes = trace.tx.length;
    print("-{I} Returned payload: %s\r\n", memcmp(input, output, bytes) ? "mismatch" : "match");
    if (!trace.final || !expected)
        return;
    uint8_t digest[DIGEST];
    char text[65];
    print("-{I} Reference %s\r\n", expected);
    if (!readTrailer(&trace.rx, digest)) {
        print("-{W} No complete SHA-256 trailer\r\n");
        return;
    }
    hex(text, digest);
    print("-{W} Untrusted %s (%s)\r\n", text, strcmp(expected, text) ? "mismatch" : "match");
    if (trace.single && software(bytes, digest)) {
        hex(text, digest);
        print("-{I} Input after DMA: %s\r\n", strcmp(expected, text) ? "changed" : "unchanged");
    }
}

static bool match(const uint8_t *digest, const char *expected)
{
    char text[65];
    hex(text, digest);
    if (!strcmp(expected, text))
        return true;
    print("-{E} Expected %s\r\n-{E} Received %s\r\n", expected, text);
    return false;
}

static void fill(uint32_t seed)
{
    for (unsigned i = 0; i < CAPACITY; ++i) {
        seed = 1664525U * seed + 1013904223U;
        input[i] = seed >> 24;
    }
}

/* Check both the independent digest and the payload returned through RX.
 * The accelerator should pass authentication-only payloads through intact. */
static bool checkMessage(unsigned bytes, const char *known, bool comparison, Layout layout, bool mcu)
{
    uint8_t ref[DIGEST], got[DIGEST], after[DIGEST];
    char expected[65];
    if (hw.mcuReserved && bytes > SHORT_RX)
        return false;
    memset(output, 0xa5, bytes);
    if (!software(bytes, ref) || (known && !match(ref, known)))
        return false;
    hex(expected, ref);
    bool ok = comparison ? startComparison(layout, mcu ? rxBank.split.sc : NULL) && finishPacket(got) : hardware(bytes, got);
    if (!ok) {
        compareRejected(expected);
        return false;
    }
    if (memcmp(input, output, bytes) || !software(bytes, after) || memcmp(ref, after, DIGEST)) {
        print("-{E} Input or looped-back payload changed\r\n");
        if (comparison) {
            stopAccelerator();
            hw.stage = "comparison payload changed";
            hw.quarantined = true;
        }
        return false;
    }
    return match(got, expected);
}

static bool check(unsigned bytes, const char *known)
{
    return checkMessage(bytes, known, false, CURRENT, false);
}

static bool abc(void)
{
    memcpy(input, "abc", 3);
    print("-{I} SHA-256(\"abc\") reference %s\r\n", abcDigest);
    if (!check(3, abcDigest))
        return false;
    print("-{I} abc passed: SA3UL and mbedTLS match the known digest\r\n");
    return true;
}

static bool compare(void)
{
    /* Keep routing, nonsecure attributes and the command label fixed.
     * Only the context encoding, storage and context IDs vary. */
    print("-{I} 1 KiB, seed 1, fixed TX command, PRIV=0 PRIVID=0. Reset afterward for 128 KiB RX.\r\n");
    unsigned passed = 0, attempted = 0;
    for (unsigned i = 0; i < 6; ++i) {
        Layout layout = (Layout)(i / 2);
        bool mcu = i % 2;
        const char *bank = mcu ? "MCU" : "OCM";
        if (!probe())
            break;
        fill(1);
        print("-{I} Trial %s / %s\r\n", layouts[layout], bank);
        readCacheStatus();
        RegisterRead before = hw.cacheMiss;
        bool ok = checkMessage(1024, NULL, true, layout, mcu);
        ++attempted;
        if (trace.completed) {
            readCacheStatus();
            if (before.state == REG_OK && hw.cacheMiss.state == REG_OK)
                print("-{I} Shared cache miss delta: %u\r\n", hw.cacheMiss.value - before.value);
            print("-{%c} %s / %s: %s, PKTERROR=0x%x PSFLAGS=0x%x\r\n",
                  ok ? 'I' : 'E', layouts[layout], bank, ok ? "PASS" : "FAIL",
                  packetError(&trace.rx), psFlags(&trace.rx));
        }
        if (trace.submitted)
            contextReport();
        if (ok)
            ++passed;
        /* A clean completion with an incorrect digest is a failed trial,
         * but it still returned both descriptors. Test the next layout. */
        if (hw.quarantined || !trace.completed)
            break;
    }
    print("-{I} Comparison: %u/%u passed, 6 planned\r\n", passed, attempted);
    return passed == 6;
}

/* Four identical packets with E,E,O,O IDs separate ID parity from submission
 * order. Next, a 2x2 comparison of eviction and destination on one layout.
 * The final trials use the Linux driver defaults if available. */
static void diagnose(void)
{
    const unsigned linuxTx = EVICT_ONLY | DEFAULT_DEST;
    const struct { const char *name; Layout layout; unsigned options; } trials[] = {
        {"baseline", CURRENT, 0}, {"baseline", CURRENT, 0},
        {"baseline", CURRENT, 0}, {"baseline", CURRENT, 0},
        {"layout", LINUX_SHA, 0}, {"evict", LINUX_SHA, EVICT_ONLY},
        {"dest", LINUX_SHA, DEFAULT_DEST}, {"both", LINUX_SHA, linuxTx},
        {"linux-sc", LINUX_SHA, linuxTx | LINUX_ATTRIBUTES},
        {"linux-rx", LINUX_SHA, linuxTx | DEFAULT_ROUTE |
            (hw.txCred.state == REG_OK ? 0U : LINUX_ATTRIBUTES)}
    };
    resourceStatus();
    readCacheStatus();
    cacheStatus();
    print("-{I} 1 KiB seed 1, OCM. E/P=packet error/PS flags; trailer is untrusted on error.\r\n"
          "-{I} evict=evict only, dest=PS0 ffff0000, both=evict+dest, linux-rx=default flow\r\n");
    if (hw.txCred.state != REG_OK)
        print("-{I} linux-sc and linux-rx use TI Linux nonsecure SC PRIV=0 PRIVID=0; ring settings unchanged\r\n");
    print("-{I}  #  trial     TX  ID  E/P  miss  SC_ID    trailer   result\r\n");

    unsigned freeIds = availableContexts(), passed = 0, attempted = 0;
    uint8_t reference[DIGEST], got[DIGEST], after[DIGEST];
    fill(1);
    if (!software(1024, reference)) {
        print("-{E} mbedTLS reference failed\r\n");
        return;
    }
    for (unsigned i = 0; i < sizeof(trials)/sizeof(*trials); ++i) {
        unsigned options = trials[i].options;
        if ((options & DEFAULT_ROUTE) && hw.defaultRxRc) {
            print("-{W} linux-rx skipped: default route unavailable\r\n");
            continue;
        }
        if ((options & LINUX_ATTRIBUTES) && hw.txCred.state == REG_OK) {
            print("-{I} linux-sc skipped: retaining readable TX credentials\r\n");
            continue;
        }
        if (!freeIds || !probe()) {
            print("-{W} Reset for fresh contexts (%s)\r\n", hw.stage);
            break;
        }
        unsigned preferred = freeIds & (i & 2U ? 0xaaaaU : 0x5555U);
        unsigned slot = __builtin_ctz(preferred ? preferred : freeIds);
        freeIds &= ~(1U << slot);
        memset(output, 0xa5, 1024);
        readCacheStatus();
        RegisterRead before = hw.cacheMiss;
        if (!startDiagnostic(trials[i].layout, options, slot)) {
            print("-{E} %s: submission failed (%s)\r\n", trials[i].name, hw.stage);
            break;
        }
        ++attempted;
        bool accepted = finishPacket(got);
        if (hw.quarantined || !trace.completed) {
            print("-{E} %s: %s; reset required\r\n", trials[i].name, hw.stage);
            break;
        }
        readCacheStatus();
        bool intact = !memcmp(input, output, 1024) && software(1024, after) &&
                      !memcmp(reference, after, DIGEST);
        bool matchDigest = accepted && !memcmp(reference, got, DIGEST);
        bool ok = intact && matchDigest;
        const Packet *rx = &trace.rx;
        print("-{%c} %2u  %-8s  %u  %3u  %x/%x  ", ok ? 'I' : 'E', i+1,
              trials[i].name, trace.ringIndex, slot + 0x80, packetError(rx), psFlags(rx));
        if (before.state == REG_OK && hw.cacheMiss.state == REG_OK)
            print("%4u  ", hw.cacheMiss.value - before.value);
        else
            print("   -  ");
        if (hw.cacheId.state == REG_OK)
            print("%08x ", hw.cacheId.value);
        else
            print("-------- ");
        if (psWords(rx) == DIGEST/4 && (rx->info & (1U << 29)))
            print("%08x  ", rx->ps[0]);
        else
            print("--------  ");
        print("%s\r\n", !intact ? "PAYLOAD" : !accepted ? "REJECT" : ok ? "PASS" : "DIGEST");
        passed += ok;
        if (!intact) {
            stopAccelerator();
            hw.stage = "diagnostic payload changed";
            hw.quarantined = true;
            print("-{E} Payload changed; reset required\r\n");
            break;
        }
    }
    print("-{%c} Diagnose: %u/%u passed. SC_ID is shared; use dump for last packet.\r\n",
          passed && passed == attempted ? 'I' : 'W', passed, attempted);
}

static bool mcuVectors(void)
{
    /* First isolate the context format with the same 1 KiB payload used
     * in the Linux test. The remaining cases use the extended bit length. */
    fill(1);
    if (!checkMessage(1024, NULL, true, MCU_PLUS, false)) {
        print("-{E} MCU+ 1 KiB context check failed\r\n");
        return false;
    }
    print("-{I} MCU+ 1 KiB context passed, PRIV=0 PRIVID=0\r\n");
    const unsigned lengths[] = {65536, 65537, 84*1024, CAPACITY};
    for (unsigned i = 0; i < sizeof(lengths)/sizeof(*lengths); ++i) {
        if (!check(lengths[i], NULL)) {
            print("-{E} MCU+ extended length failed at %u bytes\r\n", lengths[i]);
            return false;
        }
        print("-{I} MCU+ %u bytes passed\r\n", lengths[i]);
    }
    return true;
}

static bool vectors(void)
{
    /* Establish the bulk path first, even if short-message routing fails. */
    fill(1);
    if (!check(1024, NULL)) {
        print("-{E} 1 KiB DMA round trip failed\r\n");
        return false;
    }
    print("-{I} Linux 1 KiB DMA round trip passed, PRIV=0 PRIVID=0\r\n");
    /* Change payload and length repeatedly across several complete rings.
     * The engine must return a fresh digest on every invocation. */
    for (unsigned i = 0; i < 32; ++i) {
        input[i] ^= (uint8_t)(i + 1);
        if (!check(1024 + (i % 3), NULL)) {
            print("-{E} Linux context reuse failed on message %u\r\n", i + 1);
            return false;
        }
    }
    print("-{I} Linux context reuse passed (32 changing messages)\r\n");
    static const struct { const char *data, *sha; } known[] = {
        {"abc", abcDigest},
        {"abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq",
         "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1"}
    };
    for (unsigned i = 0; i < sizeof(known)/sizeof(*known); ++i) {
        unsigned n = strlen(known[i].data);
        memcpy(input, known[i].data, n);
        if (!check(n, known[i].sha)) {
            print("-{E} Known vector %u bytes failed\r\n", n);
            return false;
        }
        print("-{I} Known vector %u bytes passed\r\n", n);
    }
    /* Avoid the ambiguous RX routing interval (240..255) in TI's Linux driver. */
    const unsigned lengths[] = {1, 55, 63, 64, 65, 239, 256, 257, 1344,
                                8192, 16384, 32768, 42*1024, 65535};
    fill(1);
    for (unsigned i = 0; i < sizeof(lengths)/sizeof(*lengths); ++i) {
        if (!check(lengths[i], NULL)) {
            print("-{E} Boundary check failed at %u bytes\r\n", lengths[i]);
            return false;
        }
    }
    print("-{I} Linux lengths through 65535 bytes passed\r\n");
    if (!mcuVectors())
        return false;
    print("-{I} Length boundaries and payload integrity passed\r\n");
    return true;
}

static void rate(const char *label, unsigned kib, uint64_t bytes, uint64_t elapsed)
{
    if (!elapsed) {
        print("-{W} Timer resolution exceeded\r\n");
        return;
    }
    unsigned hundredths = (unsigned)(bytes * 100000000ULL / (elapsed * 1048576ULL));
    print("-{I} %-7s %3u KiB   %llu us   %u.%02u MiB/s\r\n", label, kib,
          (unsigned long long)elapsed, hundredths / 100, hundredths % 100);
}

typedef struct {
    uint64_t elapsed, min, max;
    unsigned count;
} Timing;

static Timing timings[sizeof(sizes)/sizeof(*sizes)][2];

static void profile(void)
{
    if (!timings[0][0].count && !timings[0][1].count) {
        print("-{W} No samples; run bench, sw or hw first\r\n");
        return;
    }
    print("-{I} Last benchmark: successful hashes, microseconds per message\r\n"
          "-{I} Engine   KiB  Count     Min     Avg     Max\r\n");
    for (unsigned i = 0; i < sizeof(sizes)/sizeof(*sizes); ++i) {
        for (unsigned mode = 0; mode < 2; ++mode) {
            const Timing *t = &timings[i][mode];
            if (t->count)
                print("-{I} %-7s %4u  %5u %7llu %7llu %7llu\r\n",
                      mode ? (sizes[i] < 64 ? "Linux" : "MCU+") : "mbedTLS",
                      sizes[i], t->count, (unsigned long long)t->min,
                      (unsigned long long)((t->elapsed + t->count/2) / t->count),
                      (unsigned long long)t->max);
        }
    }
}

static bool benchmark(bool runSw, bool runHw)
{
    fill(123);
    memset(timings, 0, sizeof(timings));
    print("-{I} Independent messages, at least 1 MiB per row; verification outside timer\r\n");
    if (runHw)
        print("-{I} SA3UL: Linux through 65535 bytes, MCU+ above; explicit RX flow %u\r\n", RX_FLOW);
    for (unsigned i = 0; i < sizeof(sizes)/sizeof(*sizes); ++i) {
        unsigned bytes = sizes[i] * 1024, runs = (1048576 + bytes - 1) / bytes;
        uint8_t ref[DIGEST], digest[DIGEST];
        if (!software(bytes, ref))
            return false;
        for (unsigned mode = 0; mode < 2; ++mode) {
            if (!(mode ? runHw : runSw))
                continue;
            bool (*hash)(uint32_t, uint8_t *) = mode ? hardware : software;
            Timing *t = &timings[i][mode];
            for (unsigned n = 0; n < runs; ++n) {
                if (cancelled()) {
                    print("-{W} Benchmark cancelled\r\n");
                    return true;
                }
                uint64_t start = nowUs();
                bool ok = hash(bytes, digest);
                uint64_t elapsed = nowUs() - start;
                if (!ok || memcmp(ref, digest, DIGEST) || (mode && memcmp(input, output, bytes))) {
                    if (mode && !ok) {
                        char expected[65];
                        hex(expected, ref);
                        compareRejected(expected);
                    }
                    print("-{E} %s %u KiB failed on iteration %u\r\n",
                          mode ? "SA3UL" : "mbedTLS", sizes[i], n + 1);
                    return false;
                }
                if (!t->count || elapsed < t->min)
                    t->min = elapsed;
                if (elapsed > t->max)
                    t->max = elapsed;
                t->elapsed += elapsed;
                ++t->count;
            }
            rate(mode ? "SA3UL" : "mbedTLS", sizes[i], bytes * runs, t->elapsed);
        }
    }
    return true;
}

static bool stream(void)
{
    print("-{I} MCU+ %s fragmented SHA-256, PRIV=0 PRIVID=0, explicit RX flow %u\r\n", streamName(streamMode), RX_FLOW);
    /* Submit each fragment and compute its software reference concurrently.
     * Only the final packet may supply the digest of the entire stream. */
    const uint32_t fragments[] = {1024, 42*1024, 84*1024, CAPACITY, 513};
    uint64_t total = 0;
    for (unsigned i = 0; i < sizeof(fragments)/sizeof(*fragments); ++i)
        total += fragments[i];
    mbedtls_sha256_context ctx;
    mbedtls_sha256_init(&ctx);
    if (mbedtls_sha256_starts_ret(&ctx, 0))
        return false;
    uint8_t ref[DIGEST], digest[DIGEST];
    for (unsigned i = 0; i < sizeof(fragments)/sizeof(*fragments); ++i) {
        uint32_t n = fragments[i];
        fill(i + 1);
        if (!(i ? continueHash(n) : startStream(total, n, streamMode)))
            return false;
        int rc = mbedtls_sha256_update_ret(&ctx, input, n);
        if (!finishPacket(digest)) {
            char expected[65];
            bool complete = trace.final && !rc && !mbedtls_sha256_finish_ret(&ctx, ref);
            if (complete)
                hex(expected, ref);
            compareRejected(complete ? expected : NULL);
            mbedtls_sha256_free(&ctx);
            return false;
        }
        if (rc || memcmp(input, output, n)) {
            stopAccelerator();
            hw.stage = "reference or fragment payload check failed";
            hw.quarantined = true;
            return false;
        }
    }
    if (mbedtls_sha256_finish_ret(&ctx, ref))
        return false;
    mbedtls_sha256_free(&ctx);
    char expected[65];
    hex(expected, ref);
    if (!match(digest, expected))
        return false;
    print("-{I} Five fragments, one SHA-256 digest: %s\r\n", expected);
    return true;
}

/* Run the same data as either one message per row or one per packet.
 * Only time hardware submission through collection, including cache work. */
static bool sweep(bool continuous)
{
    static const struct { unsigned mib, tail; } rows[] = {
        {1, 0}, {8, 1}, {64, 55}, {256, 56}, {1024, 513}
    };
    print("-{I} %s, changing data checked against mbedTLS, hardware time only\r\n",
          continuous ? streamName(streamMode) : "Independent packets");
    for (unsigned row = 0; row < sizeof(rows)/sizeof(*rows); ++row) {
        const unsigned total = (rows[row].mib << 20) + rows[row].tail;
        uint64_t elapsed = 0;
        uint8_t got[DIGEST], ref[DIGEST];
        mbedtls_sha256_context ctx;
        mbedtls_sha256_init(&ctx);
        bool ok = !continuous || !mbedtls_sha256_starts_ret(&ctx, 0);
        unsigned pos = 0;
        while (ok && pos < total) {
            if (cancelled()) {
                mbedtls_sha256_free(&ctx);
                abandonStream();
                print("-{W} Cancelled at byte %u of %u\r\n", pos, total);
                return true;
            }
            unsigned n = total - pos < CAPACITY ? total - pos : CAPACITY;
            fill(total + pos / CAPACITY);
            bool final = pos + n == total;
            ok = continuous ? !mbedtls_sha256_update_ret(&ctx, input, n) &&
                              (!final || !mbedtls_sha256_finish_ret(&ctx, ref)) : software(n, ref);
            if (!ok)
                break;
            uint64_t start = nowUs();
            ok = continuous ? (pos ? continueHash(n) : startStream(total, n, streamMode)) &&
                              finishPacket(got) : hardware(n, got);
            elapsed += nowUs() - start;
            if (ok && memcmp(input, output, n)) {
                stopAccelerator();
                hw.stage = "sweep payload changed";
                hw.quarantined = true;
                ok = false;
            }
            if (ok && (!continuous || final) && memcmp(ref, got, DIGEST)) {
                print("-{E} Digest mismatch\r\n");
                ok = false;
            }
            if (ok)
                pos += n;
        }
        mbedtls_sha256_free(&ctx);
        if (!ok) {
            abandonStream();
            print("-{E} Failed at byte %u of %u\r\n", pos, total);
            return false;
        }
        print("-{I} %u MiB + %u byte%s, %u digest%s verified\r\n", rows[row].mib, rows[row].tail,
              rows[row].tail == 1 ? "" : "s",
              continuous ? 1 : (total + CAPACITY - 1) / CAPACITY, continuous ? "" : "s");
        rate(continuous ? "stream" : "packet", CAPACITY / 1024, total, elapsed);
    }
    return true;
}

static bool large(void)
{
    /* hashlib.sha256 of 4 GiB + 128 KiB of 'a'. The final packet starts
     * precisely at the first offset that cannot fit in uint32_t. */
    const uint64_t total = (1ULL << 32) + CAPACITY;
    const char *expected = "14a0b1275dfcef55d77f3ae824cecf265154f7c02f17034e933775c59f736a36";
    uint8_t digest[DIGEST];
    memset(input, 'a', CAPACITY);
    print("-{I} 4 GiB + 128 KiB stream, Ctrl+C stops DMA until reset\r\n");
    uint64_t start = nowUs();
    for (uint64_t at = 0; at < total; at += CAPACITY) {
        if (cancelled()) {
            stopAccelerator();
            hw.stage = "stream cancelled";
            hw.quarantined = true;
            print("-{W} Stream cancelled; use reset before further tests\r\n");
            return true;
        }
        if (!(at ? continueHash(CAPACITY) : startStream(total, CAPACITY, streamMode)) || !finishPacket(digest)) {
            compareRejected(expected);
            print("-{E} Failed at byte %llu\r\n", (unsigned long long)at);
            return false;
        }
    }
    uint64_t elapsed = nowUs() - start;
    if (!match(digest, expected))
        return false;
    rate("stream", CAPACITY / 1024, total, elapsed);
    print("-{I} Full 64-bit stream digest passed\r\n");
    return true;
}

static bool stress(void)
{
    print("-{I} Checking changing payloads until Ctrl+C\r\n");
    unsigned i = 0;
    while (!cancelled()) {
        fill(i);
        unsigned n = sizes[i % (sizeof(sizes)/sizeof(*sizes))] * 1024;
        if (!check(n, NULL)) {
            print("-{E} Failed at seed %u, %u bytes\r\n", i, n);
            return false;
        }
        ++i;
        if (!(i % 512))
            print("-{I} %u messages verified\r\n", i);
    }
    print("-{I} Stopped after %u verified messages\r\n", i);
    return true;
}

void executeCommand(const char *s)
{
    if (!strcmp(s, "reset")) {
        resetToManager();
        return;
    }
    if (!strcmp(s, "help") || !strcmp(s, "?")) {
        print("@INFO SHA-256 commands:\r\n"
              "-{I} status   Last accelerator state\r\n"
              "-{I} stats    DMA and hash counters since boot\r\n"
              "-{I} profile  Last benchmark min/average/max timings\r\n"
              "-{I} monitor  Scheduler information\r\n"
              "-{I} dump     Packet and context snapshot\r\n"
              "-{I} probe    Check SA3UL and configure DMA\r\n"
              "-{I} abc      Three-byte SHA-256 known vector\r\n");
        print("-{I} diagnose Check ID order and Linux descriptors\r\n"
              "-{I} compare  Compare 3 context layouts in OCM and MCU SRAM\r\n"
              "-{I} mcu      MCU+ 1 KiB and extended lengths through 128 KiB\r\n"
              "-{I} test     Known vectors and length boundaries\r\n"
              "-{I} sw / hw  Benchmark mbedTLS or SA3UL\r\n");
        print("-{I} bench    Compare both engines\r\n"
              "-{I} fragments  Compare fragment descriptors against mbedTLS\r\n"
              "-{I} stream   Fragmented SHA-256 with concurrent reference\r\n"
              "-{I} sweep    Continuous messages through 1 GiB + 513 bytes\r\n"
              "-{I} soak     Same sizes, independent packet digests\r\n"
              "-{I} large    Stream beyond 4 GiB\r\n"
              "-{I} stress   Repeat until Ctrl+C\r\n");
        print("-{I} reset    Return to Boot Manager\r\n"
              "-{I} Up/Down history, Left/Right, Home/End, Backspace/Delete, Ctrl+U clear, Ctrl+C cancel\r\n"
              "-{I} help, ?  Show commands\r\n%s", end);
        return;
    }
    if (!strcmp(s, "stats") || !strcmp(s, "profile") || !strcmp(s, "monitor")) {
        print("@INFO SHA-256 %s:\r\n", s);
        if (!strcmp(s, "stats"))
            stats();
        else if (!strcmp(s, "profile"))
            profile();
        else
            print("-{I} WKUP R5F runs NoRTOS; no active FreeRTOS tasks\r\n");
        print("%s", end);
        return;
    }
    bool sw = !strcmp(s, "sw"), accel = !strcmp(s, "hw"), both = !strcmp(s, "bench");
    bool small = !strcmp(s, "abc"), comparison = !strcmp(s, "compare");
    bool detail = !strcmp(s, "dump"), diagnostic = !strcmp(s, "diagnose");
    bool info = detail || !strcmp(s, "status"), setup = !strcmp(s, "probe");
    if (!info && !setup && !sw && !accel && !both && !small && !comparison && !diagnostic && strcmp(s, "test") &&
        strcmp(s, "stream") && strcmp(s, "large") && strcmp(s, "stress") && strcmp(s, "mcu") &&
        strcmp(s, "fragments") && strcmp(s, "soak") && strcmp(s, "sweep")) {
        print("@WARN Unknown command; type help\r\n");
        return;
    }
    print("@INFO SHA-256 %s:\r\n", s);
    bool ok = true;
    if (info) {
        status();
        if (detail)
            dump();
        else
            stats();
    } else if (hw.quarantined || (!sw && !probe())) {
        ok = false;
    } else if (setup) {
        readCacheStatus();
        status();
    } else if (small) {
        ok = abc();
    } else if (comparison) {
        ok = compare();
    } else if (diagnostic) {
        diagnose();
    } else if (hw.mcuReserved && !sw) {
        print("-{W} Reset before running full-size hardware tests; MCU contexts occupy the RX tail.\r\n");
    } else if (sw || accel || both) {
        ok = benchmark(sw || both, accel || both);
    } else if (!strcmp(s, "test")) {
        ok = vectors();
    } else if (!strcmp(s, "mcu")) {
        ok = mcuVectors();
    } else if (!strcmp(s, "fragments")) {
        ok = fragmentTests();
    } else if (!strcmp(s, "stream")) {
        ok = stream();
    } else if (!strcmp(s, "sweep") || !strcmp(s, "soak")) {
        ok = sweep(!strcmp(s, "sweep"));
    } else if (!strcmp(s, "large")) {
        ok = large();
    } else {
        ok = stress();
    }
    if (!ok) {
        print("-{E} %s failed\r\n", s);
        status();
        if (trace.submitted && !setup)
            dump();
    }
    print("%s", end);
}
