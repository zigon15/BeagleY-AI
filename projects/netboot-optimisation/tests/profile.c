#include <assert.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include "lab.h"
#include "rx-copy.h"
#include "pipeline.h"
#include "trace-hooks.h"
#include "accelerator.h"
#include "update.h"
#include "uart-rx.h"

PipelineStats stats;
Metrics perf;
Accelerator hw;
unsigned sampleMiB = 64, inflight = 12;
bool ddrReady = true, useStream = true, useIrq = true, largeBursts = true;
static unsigned counter, runs, profiled, commands;
static char text[4096];
uint32_t cycle_count(void) { return counter; }
void cpuReport(void) {}
void requestMonitor(void) {}
void accelerator_toggle(void) {}
bool network_benchmark(void) { ++profiled; return true; }
bool network_benchmark_plain(void) { ++runs; return true; }
void dispatchCommand(const char *s) { ++commands; run(s); }
void rtosPrintf(const char *fmt, ...)
{
    va_list args;
    va_start(args, fmt);
    size_t left = sizeof(text) - strlen(text);
    int n = vsnprintf(text + strlen(text), left, fmt, args);
    va_end(args);
    assert(n >= 0 && (size_t)n < left);
}
static void send(const char *s)
{
    text[0] = 0;
    while (*s) consoleInput(*s++);
}

int main(void)
{
    send("help\r");
    assert(strstr(text, "checksum") && strstr(text, "Ctrl+C") && strstr(text, "-COMPLETE\r\n\r\nopt> "));
    send("bencx\bh\r");
    assert(runs == 1);
    send("\033[A\r");
    assert(runs == 2);
    send("prefetch 8\025PRoFile\r");
    assert(profiled == 1 && !prefetchLines && !rxTracing);
    send("checksum cpsxw\033[D\177\r");
    assert(checksumMode == SUM_CPSW);
    send("checksum off\r");
    assert(checksumMode == SUM_CPSW && strstr(text, "WARN"));
    send("sample 256\r");
    send("inflight 64\r");
    send("prefetch 8\r");
    assert(sampleMiB == 256 && inflight == 64 && prefetchLines == 8);
    send("sample 9\rinflight 0\rprefetch 9\r");
    assert(sampleMiB == 256 && inflight == 64 && prefetchLines == 8);
    send("prefetch 0\r");
    assert(!prefetchLines);
    unsigned saved = commands;
    send("bench                                         \r");
    assert(strstr(text, "Command too long") && commands == saved);
    send("bench\003");
    assert(commands == saved);
    send("install\r");
    assert(strstr(text,"Unknown command") && !card_write(0, NULL, 0) && !card_read(0, NULL, 0));
    hw.quarantined = true;
    send("bench\r");
    assert(runs == 2 && strstr(text, "reset required"));

    checksumMode = SUM_CHECK;
    assert(labCheckUdp(true));
    checksumMode = SUM_CPSW;
    assert(!labCheckUdp(true));
    assert(labCheckUdp(false));
    assert(cpswGood == 2 && softwareChecks == 2);
    _Alignas(8) uint8_t src[1344], dst[1345];
    for (unsigned i=0; i < sizeof(src); ++i) src[i] = i;
    for (prefetchLines=0; prefetchLines<=8; ++prefetchLines) {
        for (unsigned n=0; n<=sizeof(src); ++n) {
            memset(dst, 0xa5, sizeof(dst));
            copy_payload(dst, src, n, prefetchLines);
            assert(!memcmp(dst, src, n) && dst[n] == 0xa5);
        }
    }
    rxProfileReset(true);
    counter = UINT32_MAX - 4;
    rxBegin(&runs);
    counter += 10;
    rxMark(RX_CHECKSUM);
    counter += 12;
    rxSwitchedOut(&runs);
    rxSwitchedIn(&profiled);
    counter += 5000;
    rxSwitchedOut(&profiled);
    rxSwitchedIn(&runs);
    counter += 8;
    rxMark(RX_COPY);
    counter += 30;
    rxEnd();
    assert(rxCycles(RX_CONTROL) == 10 && rxCycles(RX_CHECKSUM) == 20 && rxCycles(RX_COPY) == 30);
    text[0] = 0;
    rxProfileReport(2);
    assert(strstr(text,"30 RX cycles/packet") && strstr(text,"50.0%"));
    rxProfileReset(false);
    rxBegin(&runs);
    counter += 100;
    rxEnd();
    assert(!rxCycles(RX_CONTROL));
    return 0;
}
