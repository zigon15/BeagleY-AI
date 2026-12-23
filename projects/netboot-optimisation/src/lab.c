#include <string.h>
#include "lab.h"
#include "pipeline.h"
#include "update.h"
#include "accelerator.h"
#ifndef HOST_UART
#include <drivers/soc.h>
#include <drivers/uart.h>
#include "ti_drivers_config.h"
#include "ti_drivers_open_close.h"
#include "boot-mode.h"
#include "FreeRTOS.h"
#include "task.h"
#endif

/* The shared pipeline's final worker releases verified windows. No SD
 * driver is linked into this application, even for a malformed request. */
bool card_read(uint32_t lba, void *data, uint32_t blocks) { return false; }
bool card_write(uint32_t lba, const void *data, uint32_t blocks) { return false; }

static void reset(void)
{
#ifndef HOST_UART
    uint32_t pins = devstat();
    if (!mmc1Boot(pins)) {
        rtosPrintf("@WARN Reset requires MMC1 boot\r\n");
        return;
    }
    SOC_setDevStat(pins & ~RAW_MODE);
    __asm__ volatile ("dsb sy" ::: "memory");
    if (devstat() == (pins & ~RAW_MODE)) {
        rtosPrintf("@INFO Warm reset to MMC1 filesystem boot\r\n");
        UART_flushTxFifo(gUartHandle[CONFIG_CONSOLE_UART]);
        vTaskSuspendAll();
        SOC_generateSwWarmResetMcuDomain();
        xTaskResumeAll();
    }
    SOC_setDevStat(pins);
    rtosPrintf("@ERROR Reset failed\r\n");
#endif
}

static bool setting(const char *s, const char *name, unsigned *value, unsigned limit)
{
    unsigned len = strlen(name);
    if (strncmp(s, name, len) || (s[len] && s[len] != ' ')) return false;
    const char *p = s + len;
    if (*p) {
        unsigned n = 0;
        while (*p == ' ') ++p;
        while (*p >= '0' && *p <= '9' && n <= limit) n = n*10 + (*p++ - '0');
        if (*p || (n == 0 && value != &prefetchLines) || n > limit ||
            (value == &sampleMiB && n != 8 && n != 64 && n != 256 && n != 1024)) {
            rtosPrintf("@WARN Invalid %s; see help\r\n", name);
            return true;
        }
        *value = n;
    }
    rtosPrintf("@INFO %s %u\r\n", name, *value);
    return true;
}

static void statsReport(void)
{
    rtosPrintf("@TASK Receive statistics:\r\n"
               "-{I} %u frames, peak RX ring %u, %u interrupts, %u waits\r\n"
               "-{I} %u windows received, %u verified, %u retries, peak lead %u\r\n"
               "-{I} UDP: %u CPSW valid, %u software checks, %u disagreements\r\n"
               "-{I} %llu bytes, %llu us RX wait, %llu us SHA wait\r\n-COMPLETE\r\n\r\n",
               stats.packets, stats.highWater, stats.irq[RX_EVENT], stats.waits[RX_EVENT],
               stats.received, stats.verified, stats.retries, stats.leadPeak,
               cpswGood, softwareChecks, disagreements,
               (unsigned long long)stats.bytes, (unsigned long long)stats.waitUs[RX_EVENT],
               (unsigned long long)stats.waitUs[SHA_EVENT]);
    cpuReport();
}

void run(const char *s)
{
    static const char *const modes[] = {"cpu", "check", "cpsw"};
    if (!strcmp(s,"help") || !strcmp(s,"?")) {
        rtosPrintf("@INFO Netboot RX commands:\r\n"
                   "-{I} bench       Authenticated RX throughput without cycle tracing\r\n"
                   "-{I} profile     Run with RX CPU cycle attribution\r\n"
                   "-{I} status      Show settings and endpoint\r\n"
                   "-{I} stats       Last transfer counters and task CPU\r\n"
                   "-{I} monitor     WKUP task snapshot\r\n"
                   "-{I} sample      Limit MiB: 8, 64, 256 or 1024\r\n"
                   "-{I} inflight    Window limit: 1..64\r\n"
                   "-{I} checksum    cpu, check (compare) or cpsw (software fallback)\r\n"
                   "-{I} prefetch    Copy lookahead: 0 (off) to 8 cache lines\r\n"
                   "-{I} irq         Toggle IRQ waits / polling\r\n"
                   "-{I} stream      Toggle v5 credits / v4 requests\r\n"
                   "-{I} burst       Toggle 32 / 16 packet requests\r\n"
                   "-{I} sha         Toggle SA3UL / software SHA-256\r\n"
                   "-{I} reset       Return to Boot Manager\r\n"
                   "-{I} help, ?     Commands and editing controls\r\n"
                   "-{I} Up/Down history, Left/Right, Home/End, Backspace/Delete, Ctrl+U clear, Ctrl+C cancel\r\n"
                   "-COMPLETE\r\n\r\n");
    } else if (!strcmp(s,"reset")) reset();
    else if (!strcmp(s,"stats")) statsReport();
    else if (!strcmp(s,"monitor")) requestMonitor();
    else if (!strncmp(s,"checksum ",9)) {
        for (unsigned i=0; i<3; ++i) {
            if (!strcmp(s+9, modes[i])) {
                checksumMode = (ChecksumMode)i;
                rtosPrintf("@INFO UDP checksum: %s\r\n", modes[i]);
                return;
            }
        }
        rtosPrintf("@WARN Expected checksum cpu, check or cpsw\r\n");
    }
    else if (setting(s,"sample",&sampleMiB,1024) || setting(s,"inflight",&inflight,MAX_LEAD) ||
             setting(s,"prefetch",&prefetchLines,8)) return;
    else if (!strcmp(s,"sha")) accelerator_toggle();
    else if (!strcmp(s,"status") || !strcmp(s,"irq") || !strcmp(s,"stream") || !strcmp(s,"burst")) {
        if (!strcmp(s,"irq")) useIrq = !useIrq;
        if (!strcmp(s,"stream")) useStream = !useStream;
        if (!strcmp(s,"burst")) largeBursts = !largeBursts;
        rtosPrintf("@INFO Netboot RX lab:\r\n"
                   "-{I} Host %u.%u.%u.%u:%u, read-only, DDR %s\r\n"
                   "-{I} %u MiB limit, %u windows, burst %u, %s, %s, checksum %s, prefetch %u\r\n-COMPLETE\r\n\r\n",
                   SERVER_IP >> 24, SERVER_IP >> 16 & 255, SERVER_IP >> 8 & 255, SERVER_IP & 255,
                   LAB_PORT, ddrReady ? "ready" : "unavailable", sampleMiB, inflight,
                   largeBursts ? 32 : 16, useIrq ? "IRQ" : "polling", useStream ? "v5" : "v4",
                   modes[checksumMode], prefetchLines);
    } else if (!strcmp(s,"bench") || !strcmp(s,"profile")) {
        if (!ddrReady || hw.quarantined) {
            rtosPrintf("@ERROR DDR or DMA unavailable; reset required\r\n");
            return;
        }
        bool profile = !strcmp(s,"profile");
        rxProfileReset(profile);
        bool ok = profile ? network_benchmark() : network_benchmark_plain();
        rxTracing = false;
        if (!ok) {
            rtosPrintf("@ERROR RX failed; check the lab server and benchmark key\r\n");
            return;
        }
        statsReport();
        if (profile) rxProfileReport(perf.packets);
    } else rtosPrintf("@WARN Unknown command; type help\r\n");
}
