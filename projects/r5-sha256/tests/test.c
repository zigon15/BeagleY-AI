/* Only the DMA endpoint, UART and clock are simulated. Exercise the same
 * descriptor handling, rejection and retry logic as the board. */
#include <assert.h>
#include <stdarg.h>
#include <stdio.h>
#include <mbedtls/sha256.h>
#include "lab.h"

static uint8_t source[CAPACITY] __attribute__((aligned(128)));
RxBank rxBank __attribute__((aligned(128)));
uint8_t *const input = source, *const output = (uint8_t *)&rxBank;
DmaRegion dma __attribute__((aligned(128)));
static char logbuf[8192];
static unsigned resets, probes, polls, cancelAt;
static bool failProbe, corrupt, timeout, occupied, shortPacket, shortTrailer;
static uint32_t errorFlags;
static unsigned cursor;
static uint32_t pending;
static uint64_t left, total, timer;
static mbedtls_sha256_context ctx;
static Context *active, *flushed;
static unsigned placements, submissions, completions;
static bool rejectOcm, inaccessible;
static unsigned diagCount, diagIds[CONTEXTS], diagOptions[CONTEXTS];
static bool recording, damagePayload, badRoute;
static bool replay, resolvedFlow, wrongExplicitFlow, mutateContext, rejectFragments, lastOnly;
static unsigned pinned, longMessages, fragments;

void print(const char *fmt, ...)
{
    va_list args;
    va_start(args, fmt);
    size_t n = strlen(logbuf);
    int count = vsnprintf(logbuf + n, sizeof(logbuf) - n, fmt, args);
    va_end(args);
    assert(count >= 0 && n + count < sizeof(logbuf));
}

void resetToManager(void) { ++resets; }
bool cancelled(void) { return ++polls == cancelAt; }
uint64_t nowUs(void) { return timer += 1000; }
void stopAccelerator(void) { hw.ready = false; }

bool dmaOpen(void)
{
    ++probes;
    hw.ready = !failProbe;
    hw.stage = failProbe ? "unavailable" : "DMA configured";
    hw.assigned = hw.queried = 0xff;
    hw.txCred = hw.rxCred = (RegisterRead){0x81d40000U, 0, REG_OK};
    if (inaccessible) {
        hw.txCred = (RegisterRead){0, 8, REG_ABORT};
        hw.rxCred = (RegisterRead){UINT32_MAX, 0, REG_ALL_ONES};
    }
    assert(contextAttributes(inaccessible ? 0xd40000 : hw.txCred.value, &hw.attributes));
    return hw.ready;
}

bool dmaIdle(void) { return !occupied; }

void readCacheStatus(void)
{
    hw.cacheCtrl = (RegisterRead){1, 0, REG_OK};
    hw.cacheMiss = (RegisterRead){cursor, 0, REG_OK};
    hw.cacheId = (RegisterRead){0xb0000080U, 0, REG_OK};
}

void syncContext(Context *sc, bool before)
{
    if (before) {
        assert(!pending && !flushed);
        flushed = sc;
        ++submissions;
    } else {
        assert(!pending && sc == flushed);
        flushed = NULL;
        ++completions;
    }
}

void dmaSubmit(unsigned index, uint32_t bytes)
{
    assert(cursor == index);
    Packet tx = dma.tx, rx = dma.rx;
    unsigned id = tx.control & 0xffff;
    assert(id >= 0x80 && id < 0x80 + CONTEXTS);
    unsigned slot = id - 0x80;
    if (trace.reusable) {
        assert(trace.layout == LINUX_SHA && trace.options == LINUX_SINGLE);
        assert(bytes <= UINT16_MAX && trace.single && trace.final && !trace.mcu);
        if (pinned) {
            assert(pinned == id && !(availableContexts() & (1U << slot)));
        } else {
            assert(availableContexts() & (1U << slot));
            pinned = id;
        }
    } else {
        assert(availableContexts() & (1U << slot));
        assert(id != pinned);
    }
    bool mcu = trace.mcu;
    assert(!mcu || slot >= CONTEXTS - MCU_CONTEXTS);
    active = mcu ? &rxBank.split.sc[slot - (CONTEXTS - MCU_CONTEXTS)] : &dma.sc[slot];
    assert(!mcu || (flushed == active && bytes <= SHORT_RX));
    if (recording) {
        assert(!mcu && bytes == 1024 && trace.ringIndex == cursor && diagCount < CONTEXTS);
        diagIds[diagCount] = id;
        diagOptions[diagCount++] = trace.options;
        assert(tx.info == 0x60c00400 && tx.ps[1] == 0x14080400 && tx.ps[2] == 0);
        assert(tx.status == 0x20000000);
        assert(trace.layout == (diagCount <= 4 ? CURRENT : LINUX_SHA));
    } else {
        assert(trace.options & LINUX_ATTRIBUTES);
        if (bytes > UINT16_MAX || !trace.single) {
            assert(trace.layout == MCU_PLUS && trace.options == LINUX_ATTRIBUTES);
            if (trace.single) ++longMessages;
            else ++fragments;
        }
    }
    assert(!hw.mcuReserved || bytes <= SHORT_RX);
    placements |= 1U << (trace.layout * 2 + mcu);
    Context sc = *active;
    assert(tx.context == (uint32_t)(uintptr_t)active);
    assert(!(tx.context & 127));
    if (!left) {
        if (trace.layout == LINUX_SHA) {
            assert(sc.word[3] == (0x806d0000U | (id << 8)));
            assert(sc.word[51] == 0x00540000 && !sc.word[19]);
            assert(!sc.word[48] && !sc.word[49]);
            left = total = tx.ps[1] & 65535;
        } else {
            assert(sc.word[3] == (0xc0910000U | (trace.layout == CURRENT ? id : 0U)));
            assert(sc.word[19] == 0x14540000 && !sc.word[51]);
            uint64_t bits = (uint64_t)sc.word[17] << 32 | sc.word[16];
            assert(!(bits & 7));
            left = total = bits / 8;
        }
        assert(!memcmp(&sc, &trace.initial, sizeof(sc)));
        mbedtls_sha256_init(&ctx);
        assert(!mbedtls_sha256_starts_ret(&ctx, 0));
    }
    assert(hw.ready && !pending && bytes && bytes <= CAPACITY && bytes <= left);
    assert(sc.word[2] == (trace.options & LINUX_ATTRIBUTES ? 0 : inaccessible ? 0xd40000 : 0xd40100));
    assert(tx.address == (uintptr_t)input && rx.address == (uintptr_t)output);
    assert(tx.flow == (trace.options & DEFAULT_ROUTE ? 0x3fff : 35) && tx.ret == 83);
    assert(tx.ps[0] == (trace.options & DEFAULT_DEST ? 0xffff0000U : 0x00860000U));
    uint32_t control = trace.options & EVICT_ONLY ? 0x49010000U : 0x49030000U;
    unsigned fragment = trace.mode == STREAM_FRAGMENT ? 0x49080000U :
                        trace.mode == STREAM_CONTEXT_LENGTH ? 0xc9000000U : 0xc9080000U;
    assert(tx.control == ((bytes == left ? control : fragment) | id));
    assert(tx.status == (trace.mode == STREAM_NO_TRAILER && bytes < left ? 0 : 0x20000000U));
    assert(tx.length == bytes && rx.capacity == bytes);
    if (total > UINT16_MAX && (trace.mode != STREAM_FIRST_LENGTH || left == total)) {
        assert(tx.ps[2] == 0x90000);
        assert(((uint64_t)tx.ps[3] << 32 | tx.ps[4]) == total * 8);
        assert((tx.ps[1] & 65535) == (bytes > 65535 ? 65535 : bytes));
    } else {
        assert(tx.ps[1] == (0x14080000U | (bytes > 65535 ? 65535 : bytes)));
    }
    pending = bytes;
}

bool dmaCollect(unsigned index, uint32_t bytes)
{
    assert(cursor == index && pending == bytes);
    hw.tx = 1;
    hw.rx = !timeout;
    if (timeout) {
        hw.stage = "DMA completion timeout";
        return false;
    }
    cursor = (cursor + 1) % COUNT;
    left -= pending;
    memcpy(output, input, pending);
    if (damagePayload)
        output[0] ^= 1;
    assert(!mbedtls_sha256_update_ret(&ctx, input, pending));
    Packet rx = dma.rx;
    rx.info |= pending - shortPacket;
    uint32_t flags = rejectOcm && !trace.mcu ? 0xff000000U : errorFlags;
    if (replay && !(trace.options & LINUX_ATTRIBUTES))
        flags = 0xff000000U;
    if (rejectFragments && left && trace.mode != STREAM_FRAGMENT)
        flags = 0x33000000U;
    unsigned flow = wrongExplicitFlow ? DEFAULT_FLOW : RX_FLOW;
    if ((trace.options & DEFAULT_ROUTE) && !badRoute)
        flow = resolvedFlow ? BULK_FLOW : DEFAULT_FLOW;
    rx.flow = flags | flow;
    rx.control = 0x12345678;
    if (!left) {
        uint8_t result[DIGEST];
        assert(!mbedtls_sha256_finish_ret(&ctx, result));
        mbedtls_sha256_free(&ctx);
        if (lastOnly)
            assert(!mbedtls_sha256_ret(input, pending, result, 0));
        result[0] ^= corrupt;
        rx.info |= (1U << 29) | ((shortTrailer ? 7U : 8U) << 22);
        for (unsigned i = 0; i < DIGEST; ++i)
            rx.ps[i/4] = rx.ps[i/4] << 8 | result[i];
    }
    dma.rx = rx;
    if (flags) {
        left = 0;
        if (trace.reusable)
            pinned = 0;
    } else if (!left && (!(trace.options & EVICT_ONLY) || mutateContext)) {
        active->word[3] &= 0x7fffffffU;
        active->word[authIndex(trace.layout)] = 0;
    }
    pending = 0;
    return true;
}

static void command(const char *s, const char *contains);

static void testComparison(const char *mode)
{
    inaccessible = true;
    command("probe\r", "Ring 83 CRED=read aborted (DFSR status=0x8)");
    assert(strstr(logbuf, "Ring 134 CRED=0xffffffff (invalid readback)"));
    assert(strstr(logbuf, "WKUP default (unverified)"));
    hw.rxCred = (RegisterRead){0x101, 0, REG_RESERVED};
    command("status\r", "reserved bits set");
    if (!strcmp(mode, "mismatch")) {
        corrupt = true;
        command("compare\r", "Comparison: 0/6 passed");
        assert(strstr(logbuf, "Linux / MCU: FAIL, PKTERROR=0x0 PSFLAGS=0x0"));
        assert(!hw.retry && !hw.quarantined);
        corrupt = false;
    } else if (!strcmp(mode, "mixed")) {
        rejectOcm = true;
        command("compare\r", "Comparison: 3/6 passed");
        assert(strstr(logbuf, "current / OCM: FAIL") && strstr(logbuf, "Linux / MCU: PASS"));
        assert(strstr(logbuf, "compare failed"));
    } else if (!strcmp(mode, "reject")) {
        errorFlags = 0xff000000U;
        command("abc\r", "abc failed");
        command("compare\r", "Comparison: 0/6 passed");
        assert(hw.retry && !hw.quarantined && strstr(logbuf, "SC changed words: 0"));
        errorFlags = 0;
    } else {
        command("compare\r", "Comparison: 6/6 passed");
        assert(strstr(logbuf, "SC initial owner=1 evict_done=1 auth length=8192 bits"));
        assert(strstr(logbuf, "SC returned owner=0 evict_done=1 auth length=0 bits"));
        assert(strstr(logbuf, "SC byte +64: 00002000 -> 00000000"));
    }
    assert(strstr(logbuf, "auth offset=192") && strstr(logbuf, "auth offset=64"));
    assert(placements == 63 && submissions == 3 && completions == 3);
    assert(hw.mcuReserved && !flushed);
    assert(!memcmp(&trace.returned, active, sizeof(Context)));
    Context saved[MCU_CONTEXTS];
    memcpy(saved, rxBank.split.sc, sizeof(saved));
    command("test\r", "Reset before running full-size");
    command("sw\r", "mbedTLS");
    assert(!memcmp(saved, rxBank.split.sc, sizeof(saved)));
    assert(probe() && !startHash(CAPACITY, CAPACITY));
    assert(!memcmp(saved, rxBank.split.sc, sizeof(saved)));
    rejectOcm = false;
    command("abc\r", "abc passed");
}

static void command(const char *s, const char *contains)
{
    logbuf[0] = 0;
    polls = 0;
    while (*s)
        consoleInput(*s++);
    if (!strstr(logbuf, contains)) {
        fprintf(stderr, "%s\nExpected %s\n", logbuf, contains);
        assert(false);
    }
    assert(strstr(logbuf, "sha256> "));
    if (strstr(logbuf, "@INFO SHA-256"))
        assert(strstr(logbuf, "-COMPLETE\r\n\r\nsha256> "));
}

static void testDiagnose(const char *mode)
{
    inaccessible = strcmp(mode, "diag-readable") != 0;
    command("probe\r", "queried=ff assigned=ff");
    assert(strstr(logbuf, "ID=128 done=1 error=3"));
    if (!strcmp(mode, "diag-reject"))
        errorFlags = 0xff000000U;
    if (!strcmp(mode, "diag-skip"))
        hw.defaultRxRc = -1;
    badRoute = !strcmp(mode, "diag-route");
    damagePayload = !strcmp(mode, "diag-data");
    replay = !strcmp(mode, "diag-board");
    resolvedFlow = !strcmp(mode, "diag-resolved");
    corrupt = !strcmp(mode, "diag-digest");
    timeout = !strcmp(mode, "diag-timeout");
    recording = true;
    command("diagnose\r", "Diagnose:");
    recording = false;
    assert(!strstr(logbuf, "TX EPIB") && !hw.mcuReserved);
    if (damagePayload || timeout) {
        assert(hw.quarantined && diagCount == 1);
        assert(strstr(logbuf, timeout ? "DMA completion timeout" : "PAYLOAD"));
        return;
    }
    assert(diagCount == (inaccessible && !hw.defaultRxRc ? 10U : 9U));
    assert(diagIds[0] == 128 && diagIds[1] == 130 && diagIds[2] == 129 && diagIds[3] == 131);
    for (unsigned i = 0; i < diagCount; ++i)
        for (unsigned j = 0; j < i; ++j)
            assert(diagIds[i] != diagIds[j]);
    for (unsigned i = 0; i < 5; ++i)
        assert(!diagOptions[i]);
    assert(diagOptions[5] == EVICT_ONLY && diagOptions[6] == DEFAULT_DEST);
    assert(diagOptions[7] == (DEFAULT_DEST | EVICT_ONLY));
    if (inaccessible)
        assert(diagOptions[8] == (DEFAULT_DEST | EVICT_ONLY | LINUX_ATTRIBUTES));
    else
        assert(strstr(logbuf, "retaining readable TX credentials"));
    if (hw.defaultRxRc)
        assert(strstr(logbuf, "default route unavailable"));
    else
        assert(diagOptions[diagCount-1] == (DEFAULT_ROUTE | DEFAULT_DEST | EVICT_ONLY |
                                           (inaccessible ? LINUX_ATTRIBUTES : 0)));
    if (badRoute) {
        assert(hw.quarantined && strstr(logbuf, "unexpected RX buffer"));
        return;
    }
    if (replay) {
        assert(strstr(logbuf, "2/10 passed") && !hw.quarantined);
        assert(hw.rejected == 8 && hw.digests == 2);
        assert(trace.tx.control == 0x4901008aU && trace.tx.flow == 0x3fff);
        assert(trace.rx.info == 0x62000400 && trace.rx.flow == 0x00003fff);
        const uint32_t words[] = {
            0xc52da3e1, 0x169c8425, 0x8b112620, 0x7c45426f,
            0x115d5bb6, 0x2243ceb3, 0x8f501763, 0x31cdc8d6
        };
        assert(!memcmp(trace.rx.ps, words, sizeof(words)));
        replay = false;
    } else if (errorFlags) {
        assert(strstr(logbuf, "REJECT") && strstr(logbuf, "0/10 passed"));
        assert(hw.retry && __builtin_popcount(availableContexts()) == 6);
    } else if (corrupt) {
        assert(strstr(logbuf, "DIGEST") && strstr(logbuf, "0/10 passed"));
    } else {
        assert(strstr(logbuf, diagCount == 10 ? "10/10 passed" : "9/9 passed"));
    }
    assert(!hw.quarantined);
    command("dump\r", "TX PS     ffff0000 14080400");
    errorFlags = 0;
    corrupt = false;
    command("abc\r", "abc passed");
    assert(trace.options == LINUX_SINGLE && trace.tx.flow == RX_FLOW);
    assert(trace.reusable && !hw.quarantined);
}

static void testReuse(void)
{
    inaccessible = true;
    command("test\r", "Linux context reuse passed");
    assert(!strstr(logbuf, "-{E}"));
    assert(strstr(logbuf, "MCU+ 131072 bytes passed"));
    assert(longMessages == 4 && !fragments);
    assert(hw.reuses > 32 && __builtin_popcount(availableContexts()) == CONTEXTS - 1);
    unsigned id = pinned;
    Context original = dma.sc[id - 0x80U];
    command("mcu\r", "MCU+ 1 KiB context passed");
    assert(longMessages == 8 && trace.layout == MCU_PLUS && trace.tx.flow == 35);
    command("stream\r", "Five fragments");
    assert(fragments == 5);
    command("hw\r", "SA3UL   128 KiB");
    assert(!strstr(logbuf, "-{E}") && hw.reuses > 1024);
    assert(id == pinned && !memcmp(&original, &dma.sc[id - 0x80U], sizeof(original)));
    command("stats\r", "Linux context reuses=");
    command("profile\r", "Last benchmark");
    assert(strstr(logbuf, "Linux") && strstr(logbuf, "MCU+"));
    errorFlags = 0xff000000;
    command("abc\r", "abc failed");
    assert(!pinned && hw.retry);
    errorFlags = 0;
    command("abc\r", "abc passed");
    assert(id != pinned && !(availableContexts() & (1U << (id - 0x80U))));
}

static void testEditor(void)
{
    command("profile\r", "No samples");
    command("monitor\r", "NoRTOS");
    command("  STTUS\033[H\033[C\033[C\033[C\033[Ca\033[F  \r\n", "@INFO SHA-256 status:");
    command("stxats\033[1~\033[C\033[C\033[3~\033[4~\n", "@INFO SHA-256 stats:");
    command("staxus\033[D\033[D\177t\r", "@INFO SHA-256 status:");
    command("reset\025HeLp\r", "Up/Down history");
    command("reset\003", "sha256> ");
    command("abcdefghijklmnopqrstuvwxyz0123456789\033[A\177reset\r", "Command too long");
    command("status\r", "@INFO SHA-256 status:");
    command("stts\033[D\033[D\033[A\033[Ba\r", "@INFO SHA-256 stats:");
    command("\033[A\r", "@INFO SHA-256 stats:");
    command("monitor\r", "NoRTOS");
    command("dump\r", "No packet");
    command("help\r", "commands:");
    command("profile\r", "No samples");
    command("stats\r", "DMA packets");
    command("status\r", "not probed");
    command("?\r", "commands:");
    command("profile\r", "No samples");
    command("\033[A\033[A\033[A\033[A\033[A\033[A\033[A\033[A\033[A\r", "NoRTOS");
    assert(!resets && !probes);
}

/* A fresh process models a reboot: there is intentionally no API for
 * clearing quarantine or restoring ownership of a timed-out buffer. */
static void testQuarantine(const char *mode)
{
    if (!strcmp(mode, "changed")) {
        mutateContext = true;
        command("abc\r", "reusable SHA-256 context changed");
    } else if (!strcmp(mode, "explicit")) {
        wrongExplicitFlow = true;
        command("abc\r", "unexpected RX buffer");
    } else if (!strcmp(mode, "drain")) {
        occupied = true;
        command("abc\r", "rings still occupied after hash");
    } else if (!strcmp(mode, "busy")) {
        occupied = true;
        errorFlags = 0xff000000U;
        command("test\r", "rings still occupied");
    } else if (!strcmp(mode, "short")) {
        shortPacket = true;
        command("test\r", "unexpected RX buffer");
    } else if (!strcmp(mode, "trailer")) {
        shortTrailer = true;
        command("test\r", "invalid SHA-256 trailer");
    } else {
        assert(!strcmp(mode, "exhaust"));
        errorFlags = 0xff000000U;
        for (unsigned i = 0; i < CONTEXTS - 1; ++i) {
            command("test\r", "DMA idle");
            assert(hw.retry && !hw.quarantined);
            assert((trace.tx.control & 65535U) == 0x80 + i);
        }
        command("test\r", "no fresh contexts left");
    }
    assert(!hw.ready && hw.quarantined && !hw.retry);
    command("probe\r", "probe failed");
    command("sw\r", "sw failed");
    command("reset\r", "sha256> ");
    assert(probes == 1 && resets == 1);
}

int main(int argc, char **argv)
{
    assert(bindBuffers(input, output));
    assert(!bindBuffersSized(input, output, 0));
    assert(!bindBuffersSized(input, output, 1U << 22));
    if (argc == 2 && !strcmp(argv[1], "sweep")) {
        command("help\r", "sweep");
        assert(strstr(logbuf, "soak") && strstr(logbuf, "Up/Down"));
        cancelAt = 8 + 65 + 1;
        command("soak\r", "8 MiB + 1 byte, 65 digests verified");
        assert(strstr(logbuf, "Cancelled at byte 0") && hw.digests == 73);
        command("sweep\r", "8 MiB + 1 byte, 1 digest verified");
        assert(hw.digests == 75 && fragments == 73);
        cancelAt = 0;
        lastOnly = true;
        command("fragments\r", "final packet only");
        assert(strstr(logbuf, "fragments failed") && !strstr(logbuf, "Selected"));
        command("sweep\r", "Digest mismatch");
        lastOnly = false;
        errorFlags = 0x33000000U;
        command("sweep\r", "Failed at byte 0 of 1048576");
        assert(hw.retry && !hw.quarantined);
        return 0;
    }
    if (argc == 2 && !strcmp(argv[1], "fragment-failure")) {
        errorFlags = 0x33000000U;
        command("fragments\r", "fragments failed");
        assert(strstr(logbuf, "0/2 packets  E/P=3/3"));
        assert(!strstr(logbuf, "Selected") && !strstr(logbuf, "PASS"));
        assert(hw.rejected == 3 * STREAM_COUNT && !hw.quarantined);
        return 0;
    }
    if (argc == 2 && (!strcmp(argv[1], "fragments") || !strcmp(argv[1], "fragment-reject"))) {
        rejectFragments = !strcmp(argv[1], "fragment-reject");
        command("fragments\r", rejectFragments ? "Selected fragment-only" : "Selected TI");
        if (rejectFragments) assert(strstr(logbuf, "E/P=3/3"));
        command("stream\r", "Five fragments");
        return 0;
    }
    if (argc == 2) {
        if (!strcmp(argv[1], "reuse"))
            testReuse();
        else if (!strcmp(argv[1], "editor"))
            testEditor();
        else if (!strncmp(argv[1], "diag-", 5))
            testDiagnose(argv[1]);
        else if (!strcmp(argv[1], "compare") || !strcmp(argv[1], "mixed") ||
            !strcmp(argv[1], "reject") || !strcmp(argv[1], "mismatch"))
            testComparison(argv[1]);
        else
            testQuarantine(argv[1]);
        return 0;
    }
    uint32_t next;
    assert(managerPins(0x12c3, &next) && next == 0x1243);
    assert(!managerPins(0x1243, &next) && !managerPins(0x10c3, &next));
    assert(!managerPins(0x12cb, &next));
    uint32_t attributes;
    assert(classifyRead(0, false, true) == REG_OK);
    assert(classifyRead(UINT32_MAX, true, true) == REG_ABORT);
    assert(classifyRead(UINT32_MAX, false, true) == REG_ALL_ONES);
    assert(classifyRead(1, false, true) == REG_RESERVED);
    assert(classifyRead(0x81d40000, false, true) == REG_OK);
    assert(classifyRead(1, false, false) == REG_OK);
    assert(!contextAttributes(0x04d40000, &attributes));
    assert(!contextAttributes(0x00c30000, &attributes));
    assert(contextAttributes(0x82d40000, &attributes) && attributes == 0x00d40200);
    assert(contextAttributes(0, &attributes) && !attributes);
    command("dump\r", "No packet submitted");
    command("?\r\n", "Return to Boot Manager");
    command("STATUS\r", "not probed");
    command("sw\n", "mbedTLS");
    command("reset\003", "sha256> ");
    command("                                reset\r", "Command too long");
    assert(!probes && !resets);
    failProbe = true;
    command("probe\r", "unavailable");
    command(" resx\bet  \r\n", "sha256> ");
    assert(resets == 1);
    failProbe = false;
    command("probe\r", "DMA configured");
    assert(strstr(logbuf, "TX ring, PRIV=1 PRIVID=212"));
    command("abc\r", "abc passed");
    assert(trace.tx.length == 3 && !memcmp(input, "abc", 3));
    command("dump\r", "message length=24 bits from command label");
    errorFlags = 0xff000000U;
    command("test\r", "1 KiB DMA round trip failed");
    assert(hw.retry && !hw.quarantined && hw.ready);
    assert(strstr(logbuf, "info=0x62000400 flags=0xff000023"));
    assert(strstr(logbuf, "PKTERROR=0xf PSFLAGS=0xf"));
    assert(strstr(logbuf, "Returned payload: match"));
    assert(strstr(logbuf, "Untrusted ") && strstr(logbuf, "(match)"));
    assert(strstr(logbuf, "Input after DMA: unchanged"));
    assert(!strstr(logbuf, "round trip passed"));
    command("dump\r", "RX EPIB   00000000 12345678");
    assert(strstr(logbuf, "ID=128 TX ID=128 aligned128=1"));
    uint32_t oldContext = trace.tx.context;
    command("probe\r", "ready for fresh context");
    assert(!hw.retry && !hw.quarantined && cursor == 2);
    corrupt = true;
    errorFlags = 0x01000000;
    command("test\r", "PKTERROR=0x0 PSFLAGS=0x1");
    assert(strstr(logbuf, "(mismatch)") && trace.tx.context != oldContext);
    corrupt = false;
    errorFlags = 0x20000000;
    command("stream\r", "PKTERROR=0x2 PSFLAGS=0x0");
    assert(!strstr(logbuf, "Untrusted "));
    errorFlags = 0;
    command("test\r", "Length boundaries and payload integrity passed");
    command("stream\r", "Five fragments");
    command("bench\r", "SA3UL   128 KiB");
    assert(!strstr(logbuf, "-{E}"));
    corrupt = true;
    command("test\r", "1 KiB DMA round trip failed");
    command("hw\r", "hw failed");
    corrupt = false;
    cancelAt = 4;
    command("stress\r", "Stopped after 3");
    cancelAt = 0;
    command("large\r", "Full 64-bit stream digest passed");
    assert(fragments >= 32769 && total == (1ULL << 32) + CAPACITY);
    timeout = true;
    command("test\r", "DMA completion timeout");
    assert(hw.quarantined && !hw.ready && !hw.retry);
    assert(!strstr(logbuf, "Untrusted ") && !strstr(logbuf, "Returned payload:"));
    command("dump\r", "RX unavailable");
    command("probe\r", "probe failed");
    assert(probes == 2);
    command("reset\n", "sha256> ");
    assert(resets == 2);
    return 0;
}
