#include "boot_profile.h"
#include "gtc_time.h"
#include "mailbox.h"
#include "rtosprint.h"
#include <kernel/nortos/dpl/common/printf.h>

struct wkup_timing wkup;

/* Convert cumulative timestamps, then subtract. The non-overlapping rows add
 * up to the project total even when several steps are sub-microsecond. */
typedef struct {
    char text[2560];
    size_t used;
    uint64_t lastUs;
    bool invalid;
} Report;

static void duration(Report *r, const char *label, uint64_t us)
{
    if (r->invalid)
        return;
    int n = snprintf(r->text + r->used, sizeof(r->text) - r->used,
                     "-{I} %s: %u.%03u ms\r\n", label, (unsigned)(us / 1000), (unsigned)(us % 1000));
    if (n < 0 || (size_t)n >= sizeof(r->text) - r->used)
        r->invalid = true;
    else
        r->used += n;
}

static __attribute__((noinline)) void step(Report *r, const char *label, uint64_t nowUs)
{
    if (nowUs < r->lastUs)
        r->invalid = true;
    duration(r, label, nowUs - r->lastUs);
    r->lastUs = nowUs;
}

static __attribute__((noinline)) uint64_t stamp(const struct boot_timing *b, uint64_t count)
{
    return b->initUs + gtcToUsec(count - b->initCount, b->gtcHz);
}

static void dspPreparation(Report *r, const struct boot_timing *b)
{
    step(r, "C75 request", stamp(b, b->requested));
    step(r, "C75 clock", stamp(b, b->clocked));
    step(r, "C75 power/reset", stamp(b, b->powered));
    step(r, "C75 L2 initialization", stamp(b, b->ramReady));
}

void reportBootTiming(uint32_t hz, uint64_t appUs, uint64_t roundTripUs)
{
    const struct boot_timing b = *BOOT_TIMING;
    Report r = {0};
    if (!hz || b.gtcHz != hz || b.initCount > wkup.result || wkup.request > wkup.result) {
        rtosPrintf("@INFO Boot timing:\r\n"
                   "-{W} Invalid SBL/GTC handoff; local timings only\r\n"
                   "-{I} WKUP app to C75 result: %u us\r\n-{I} DSP round trip: %u us\r\n"
                   "-COMPLETE\r\n\r\n", (unsigned)appUs, (unsigned)roundTripUs);
        return;
    }

    step(&r, "SBL system and clocks", b.uartStartUs);
    step(&r, "SBL UART open", b.uartReadyUs);
    step(&r, "Startup log enqueue", b.dmaStartUs);
    step(&r, "UDMA initialization", b.dmaReadyUs);
    step(&r, "Remaining system init (GTC/SD/GPIO)", b.initUs);

#define AT(count) stamp(&b, (count))
    step(&r, "SD initialization before DDR", AT(b.ddrStart));
    step(&r, "DDR initialization", AT(b.ddrDone));
    step(&r, "DDR clock and memory checks", AT(b.ddrCheck));
    if (b.prepareStart < b.ddrDone) {
        duration(&r, "  C75 setup during training", gtcToUsec(b.ramReady - b.prepareStart, hz));
    } else if (b.prepareStart <= b.sdOpen) {
        step(&r, "MMC1 through CMD11", AT(b.prepareStart));
        dspPreparation(&r, &b);
    }
    if (b.romRead) {
        duration(&r, "  ROM SD handoff and FAT check", gtcToUsec(b.readStart - b.sdOpen, hz));
        duration(&r, "  SD read to completion check", gtcToUsec(b.readEnd - b.readStart, hz));
        duration(&r, "  SRAM authentication and parse", gtcToUsec(b.parsed - b.parseStart, hz));
    } else {
        step(&r, "MMC1 remaining open", AT(b.sdOpen));
        step(&r, "SD speed negotiation and check", AT(b.sdReady));
        step(&r, "UDMA and board open", AT(b.dmaOpen));
        if (b.mountStart != b.dmaOpen)
            step(&r, "Failed high-speed load and recovery", AT(b.mountStart));
        step(&r, "FAT mount", AT(b.mounted));
        step(&r, "App open and size", AT(b.fileOpen));
        step(&r, "Load log enqueue", AT(b.readStart));
        step(&r, "SD app read", AT(b.readEnd));
        step(&r, "File close and loader open", AT(b.parseStart));
        if (b.authenticated)
            step(&r, "Image authentication", AT(b.authenticated));
        step(&r, "Multicore header parse", AT(b.parsed));
        if (b.prepareStart > b.sdOpen) {
            step(&r, "MCU power release", AT(b.prepareStart));
            dspPreparation(&r, &b);
        }
    }
    step(&r, "Core checks and copy setup", AT(b.copyStart));
    step(&r, "C75 firmware copy", AT(b.dspLoaded));
    step(&r, "Mailbox clear", AT(b.launchCount));
    uint64_t launchUs = r.lastUs;
    step(&r, "Mailbox cache sync", AT(b.cacheDone));
    step(&r, "C75 release", AT(b.dspReleased));
    step(&r, "SD restore for ROM", AT(b.sdRestored));
    step(&r, "WKUP app and device manager load", AT(b.dmLoaded));
    step(&r, "Final log enqueue", AT(b.flushStart));
    step(&r, "SBL UART flush", AT(b.flushed));
    step(&r, "SBL close and SD release", AT(b.handoff));
    step(&r, "WKUP self-reset to main", AT(wkup.main));
    step(&r, "WKUP DPL and IPC init", AT(wkup.systemReady));
    step(&r, "FreeRTOS start to first task", AT(wkup.entry));
    uint64_t entryUs = r.lastUs;
    step(&r, "C75 ready wait and vector setup", AT(wkup.request));
    step(&r, "DSP round trip", AT(wkup.result));
    uint64_t resultUs = r.lastUs;
    /* The device manager and the vector worker run concurrently. */
    r.lastUs = entryUs;
    step(&r, "  SCI init and UART open (parallel)", AT(wkup.uartReady));
    step(&r, "  Board and SCI Server startup", AT(wkup.serverReady));
    step(&r, "  System firmware ABI check", AT(wkup.servicesReady));
    r.lastUs = r.lastUs > resultUs ? r.lastUs : resultUs;
    step(&r, "  Result report and UART task", AT(wkup.uartTask));
    step(&r, "  Monitor task creation", AT(wkup.monitorTask));
#undef AT

    if (r.invalid) {
        rtosPrintf("@INFO Boot timing:\r\n-{E} Invalid boot milestones\r\n-COMPLETE\r\n\r\n");
        return;
    }
    /* C75 runs in parallel with UART handoff and WKUP startup. Its times and
     * any foreground TX stalls are diagnostics, not extra boot time. */
    uint64_t dspEntry = MAILBOX->dspEntry, request = MAILBOX->dspRequest;
    uint64_t start = MAILBOX->sumStart, end = MAILBOX->sumEnd, publish = MAILBOX->publish;
    bool dspValid = dspEntry >= b.launchCount && dspEntry <= request && request >= wkup.request &&
                    request <= start && start <= end && end <= publish && publish <= wkup.result;
    if (dspValid) {
        duration(&r, "  C75 launch to app (parallel)", gtcToUsec(dspEntry - b.launchCount, hz));
        duration(&r, "  C75 setup/wait for request", gtcToUsec(request - dspEntry, hz));
        duration(&r, "  Request to C75 pickup", gtcToUsec(request - wkup.request, hz));
        /* The 16-element sum may be shorter than a microsecond. Report the
         * raw measurement as well, including the DSP's ordering fences. */
        char sumLabel[80];
        snprintf(sumLabel, sizeof(sumLabel), "  C75 vector sum (%u GTC ticks at %u Hz)",
                 (unsigned)(end - start), (unsigned)hz);
        duration(&r, sumLabel, gtcToUsec(end - start, hz));
        duration(&r, "  C75 publish to WKUP read", gtcToUsec(wkup.result - publish, hz));
    }
    duration(&r, "SBL clock start to core launch", launchUs);
    duration(&r, "Core launch to WKUP app", entryUs - launchUs);
    duration(&r, "WKUP app to C75 result", resultUs - entryUs);
    duration(&r, "Project boot to C75 result", resultUs);
    duration(&r, "Project boot to all tasks created", r.lastUs);
    duration(&r, "Tickless init and calibration (after result)", wkup.calibrationUs);
    rtosPrintf("@INFO Boot timing:\r\n"
               "-{I} SD: %u MHz, %u bytes, ITAP %u | IPC request: %s, reply: %s\r\n"
               "-{I} UART ring full wait (included): SBL %u us, WKUP %u us\r\n"
               "%s%s-COMPLETE\r\n\r\n",
               (unsigned)b.sdMHz, (unsigned)b.imageBytes, (unsigned)b.sdTap,
               MAILBOX->dspNotify ? "IRQ" : "DDR", wkup.notify ? "IRQ" : "DDR",
               (unsigned)b.blockedUs, (unsigned)wkup.blockedUs, r.text,
               r.invalid ? "-{E} Report too long\r\n" :
               dspValid ? "" : "-{W} C75 counter samples unavailable\r\n");
}
