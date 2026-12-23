#include <stdarg.h>
#include <string.h>
#include <drivers/bootloader.h>
#include <drivers/soc.h>
#include <kernel/dpl/CacheP.h>
#include <kernel/dpl/HwiP.h>
#include <kernel/dpl/MpuP_armv7.h>
#include <kernel/nortos/dpl/common/printf.h>
#include "ti_drivers_config.h"
#include "console-uart.h"
#include "FreeRTOS.h"
#include "task.h"
#include "semphr.h"
#include "update.h"
#include "sd.h"
#include "pipeline.h"
#include "accelerator.h"
#include "uart-rx.h"
#include "ethernet.h"
#include "boot-mode.h"
#include "menu.h"

#ifdef NETBOOT_RX_LAB
#include "lab.h"
#else
#define PROJECT "netboot"
#define R5_PROMPT "net> "
static bool card;
#endif

extern MpuP_Config gMpuConfig;
static UART_Handle uart;
static StaticSemaphore_t lock;
static SemaphoreHandle_t consoleLock;
static TaskHandle_t manager, cli;
static const char *command;
static StaticTask_t controls[6];
static uint32_t taskBase;

void HwiP_user_data_abort_handler_c(DFSR dfsr, ADFSR adfsr, uint32_t addr, uint32_t lr, uint32_t spsr)
{
    if (shaProbeAbort(addr, dfsr.status, dfsr.rw, spsr))
        return;
    for (;;) {}
}

void sram_sync(void *data, uint32_t size)
{
    CacheP_wbInv(data, size, CacheP_TYPE_ALLD);
    __asm__ volatile ("dsb sy" ::: "memory");
}

void progress_write(const char *text)
{
    UART_Transaction tx;
    UART_Transaction_init(&tx);
    tx.buf = (void *)text;
    tx.count = strlen(text);
    xSemaphoreTake(consoleLock, portMAX_DELAY);
    UART_write(uart, &tx);
    xSemaphoreGive(consoleLock);
}

void rtosPrintf(const char *format, ...)
{
    char text[1152];
    va_list args;
    va_start(args, format);
    int n = vsnprintf(text, sizeof(text), format, args);
    va_end(args);
    progress_write(n >= 0 && n < (int)sizeof(text) ? text : "@ERROR Report too long\r\n");
}

#ifndef NETBOOT_RX_LAB
static void restart(const char *project)
{
    uint32_t old = devstat();
    if (!mmc1Boot(old) || (old & RAW_MODE) || (project && !card)) {
        rtosPrintf("@WARN Return requires a netboot MMC1 boot\r\n");
        return;
    }
    uint32_t next = project ? old | RAW_MODE : old;
    SOC_setDevStat(next);
    __asm__ volatile ("dsb sy" ::: "memory");
    if (devstat() == next) {
        if (card) sd_close();
        card = false;
        rtosPrintf("@INFO Booting %s\r\n", project ? project : "Boot Manager");
        UART_flushTxFifo(uart);
        vTaskSuspendAll();
        SOC_generateSwWarmResetMcuDomain();
        xTaskResumeAll();
        vTaskDelay(pdMS_TO_TICKS(1000));
    }
    SOC_setDevStat(old);
    rtosPrintf("@ERROR Reset failed\r\n");
}

static unsigned latency(unsigned percent)
{
    uint64_t n = 0;
    for (unsigned i = 0; i < 32 && stats.writes; ++i) {
        n += stats.histogram[i];
        if (100 * n >= (uint64_t)stats.writes * percent) return 1U << i;
    }
    return 0;
}

static void report(void)
{
    unsigned batch = stats.irq[0] ? (unsigned)((uint64_t)stats.packets * 10 / stats.irq[0]) : 0;
    rtosPrintf("@TASK Pipeline (stage times overlap):\r\n"
               "-{I} RX %u windows, verified %u, SD writes %u, retries %u, peak %u/%u inputs\r\n"
               "-{I} Early requests %u, final burst limit %u, peak lead %u, backoffs %u\r\n"
               "-{I} Frames %u, peak RX ring %u/%u, frames per RX IRQ %u.%u\r\n"
               "-{I} Write p50/p95/p99 upper bounds (us) %u/%u/%u\r\n"
               "-{I} Hash %llu us, SD writes %llu us, completed %llu bytes\r\n"
               "-{I} IRQ RX/SHA/SD %u/%u/%u, waits %u/%u/%u, missed wakes %u/%u/%u\r\n"
               "-{I} Wait us RX/SHA/SD %llu/%llu/%llu\r\n-COMPLETE\r\n\r\n",
               stats.received, stats.verified, stats.writes, stats.retries, stats.peak,
               stats.capacity, stats.prefetched, stats.burst, stats.leadPeak, stats.backoffs,
               stats.packets, stats.highWater, RX_COUNT, batch/10, batch%10,
               latency(50), latency(95), latency(99),
               (unsigned long long)stats.hashUs, (unsigned long long)stats.writeUs,
               (unsigned long long)stats.bytes, stats.irq[0], stats.irq[1], stats.irq[2],
               stats.waits[0], stats.waits[1], stats.waits[2], stats.timeouts[0], stats.timeouts[1],
               stats.timeouts[2], (unsigned long long)stats.waitUs[0],
               (unsigned long long)stats.waitUs[1], (unsigned long long)stats.waitUs[2]);
    cpuReport();
}

static bool setting(const char *s, const char *name, unsigned *value, unsigned max)
{
    size_t len = strlen(name);
    if (strncmp(s, name, len) || (s[len] && s[len] != ' ')) return false;
    const char *p = s + len;
    if (*p) {
        unsigned n = 0;
        while (*p == ' ') ++p;
        while (*p >= '0' && *p <= '9' && n <= max) n = n * 10 + *p++ - '0';
        if (*p || !n || n > max || (value == &sampleMiB && n != 8 && n != 64 && n != 256 && n != 1024)) {
            rtosPrintf("@WARN Invalid %s; see help\r\n", name);
            return true;
        }
        *value = n;
    }
    rtosPrintf("@INFO %s %u\r\n", name, *value);
    return true;
}

static void run(const char *s)
{
    Manifest image;
    if (!strcmp(s,"help") || !strcmp(s,"?")) {
        showCommands();
    } else if (!strcmp(s,"reset")) restart(NULL);
    else if (!strcmp(s,"monitor")) requestMonitor();
    else if (!strcmp(s,"profile")) { report_metrics(); cpuReport(); }
    else if (!strcmp(s,"stats")) report();
    else if (!strcmp(s,"status")) {
        const char *name = card && installed_manifest(&image) ? image.name : "none";
        report_begin("Boot Manager status");
        report_log('I', "Installed: %s", name);
        report_log('I', "WKUP R5F: stacks at 0x%08x, %s, burst %u",
                   taskBase, useIrq ? "IRQ preferred" : "polling", largeBursts ? 32 : 16);
        if (card) sd_info();
        else report_log('W', "No netboot card; console only");
        memoryReport();
        report_end();
    } else if (!strcmp(s,"ddr") || !strcmp(s,"memory")) {
        report_begin("Memory");
        memoryReport();
        report_end();
    }
    else if (setting(s,"inflight",&inflight,MAX_LEAD) || setting(s,"write",&writeKiB,1024) ||
             setting(s,"sample",&sampleMiB,1024)) return;
    else if (!strcmp(s,"benchddr") && ddrReady && !hw.quarantined) memoryBench();
    else if (!strcmp(s,"benchsha") && ddrReady && !hw.quarantined) {
        if (!shaBench()) rtosPrintf("@ERROR DDR SHA test failed\r\n");
    }
    else if (!strcmp(s,"stream")) {
        useStream = !useStream;
        rtosPrintf("@INFO %s\r\n", useStream ? "v5 credits preferred" : "v4 requests");
    } else if (!strcmp(s,"burst")) {
        largeBursts = !largeBursts;
        rtosPrintf("@INFO Up to %u packets per request\r\n", largeBursts ? 32 : 16);
    } else if (!strcmp(s,"irq")) {
        useIrq = !useIrq;
        rtosPrintf("@INFO %s\r\n", useIrq ? "IRQ preferred" : "Polling");
    } else if (!strcmp(s,"sha")) accelerator_toggle();
    else if (hw.quarantined) rtosPrintf("@ERROR DMA quarantine; use reset\r\n");
    else if (!card) rtosPrintf("@WARN Requires a valid paired netboot card\r\n");
    else if (!strcmp(s,"benchwrite")) {
        if (!sd_write_benchmark()) rtosPrintf("@ERROR Scratch write test failed\r\n");
    }
    else if (!ddrReady && strcmp(s,"recover") && strcmp(s,"boot"))
        rtosPrintf("@WARN DDR unavailable; local boot and recovery only\r\n");
    else if (!strcmp(s,"benchverify")) sd_verify_benchmark();
    else if (!strcmp(s,"bench")) {
        if (!network_benchmark()) rtosPrintf("@ERROR RX benchmark failed\r\n");
        report();
    } else if (!strcmp(s,"benchsd") || !strcmp(s,"benchloop")) {
        rtosPrintf("@INFO Testing reserved SD scratch area\r\n");
        bool ok = !strcmp(s,"benchloop") ? network_sd_loop() : network_sd_benchmark();
        report();
        rtosPrintf(ok ? "@INFO Scratch verified and restored\r\n" : "@ERROR Scratch benchmark failed\r\n");
    } else if (!strcmp(s,"install") || !strcmp(s,"recover")) {
        bool ok = !strcmp(s,"install") ? network_update() : restore_local();
        if (!strcmp(s,"install")) report();
        if (!ok)
            rtosPrintf("@ERROR Installation failed; reset returns to P3\r\n");
        else
            rtosPrintf("@INFO Installation verified. Use boot to start it or reset to return to P3.\r\n");
    } else if (!strcmp(s,"boot")) {
        if (cached(&image)) restart(image.name);
        else rtosPrintf("@ERROR No verified project\r\n");
    } else rtosPrintf("@WARN Unknown command; type help\r\n");
}

static void bootMenu(void)
{
    Manifest image;
    bool automatic = ddrReady;
    for (;;) {
        showBootMenu(installed_manifest(&image) ? image.name : "none", automatic);
        int key = consoleKey(automatic ? 3000 : 0);
        automatic = false;
        progress_write("\r\n");
        if (key == 'c') return;
        if (key == 'r' || key == 'a') { restart(NULL); return; }
        if (key == 'd') {
            while (!hw.quarantined) {
                showDiagnostics();
                key = consoleKey(0);
                progress_write("\r\n");
                if (key == 'm') break;
                switch (key) {
                case '1': run("bench"); break;
                case '2': case '3': hash_benchmark(key == '3'); break;
                case '4': sd_benchmark(); break;
                case '5': run("profile"); break;
                case '6': if (ddrReady) network_benchmark_plain(); break;
                case 's':
                    if (!test_transfer_buffers()) {
                        rtosPrintf("@ERROR MCU SRAM test failed; console only\r\n");
                        card = false;
                        return;
                    }
                    rtosPrintf("@INFO MCU SRAM test passed\r\n");
                    break;
                case 'p': sd_toggle_dma(); sd_info(); break;
                case 'h': sd_toggle_speed(); sd_info(); break;
                case 'a': accelerator_toggle(); break;
                case 'v': case 'V': if (ddrReady) accelerator_validate(key == 'V'); break;
                case 'w':
                    rtosPrintf("@WARN Write reserved SD scratch? Press y to confirm.\r\n");
                    if (consoleKey(0) == 'y') run("benchwrite");
                    break;
                }
            }
            if (hw.quarantined) return;
            continue;
        }
        bool updated = false;
        if (key == 'l') {
            updated = restore_local();
            if (!updated) continue;
        } else if (key == 'n' || key == -1) {
            if (ddrReady) updated = network_update();
            if (hw.quarantined) return;
            if (!updated) rtosPrintf("@WARN Network update failed; checking installed project\r\n");
        } else if (key != '\r' && key != '\n' && key != 'b') continue;
        if (updated ? boot_verified(&image) : cached(&image)) {
            restart(image.name);
            return;
        }
        rtosPrintf("@WARN No verified project; use n or l\r\n");
    }
}

#endif

void dispatchCommand(const char *s)
{
    command = s;
    xTaskNotifyGive(manager);
    ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
}

static void cliTask(void *arg)
{
    cli = xTaskGetCurrentTaskHandle();
    ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
    progress_write("Type help for commands.\r\n" R5_PROMPT);
    for (;;) consoleDrain();
}

static void managerTask(void *arg)
{
    manager = xTaskGetCurrentTaskHandle();
    configureConsoleUart();
    Drivers_uartOpen();
    uart = gUartHandle[CONFIG_CONSOLE_UART];
    configASSERT(uart);
    consoleStart(UART_getBaseAddr(uart));
    rtosPrintf("\r\n\r\n----- STARTUP " PROJECT " -----\r\n");
#ifndef NETBOOT_RX_LAB
    uint32_t pins = devstat();
#endif
    report_begin("System initialization");
    report_log('I', "WKUP R5F: %u MHz", (unsigned)(SOC_getSelfCpuClk() / 1000000U));
    if (!memoryOpen()) report_log('W', "LPDDR4 unavailable; networking disabled");
    if (test_transfer_buffers() && gMpuConfig.numRegions < 16) {
        MpuP_RegionAttrs attrs = {.isEnable=1, .isCacheable=1, .isBufferable=1,
            .tex=1, .isExecuteNever=1, .accessPerm=MpuP_AP_ALL_RW};
        MpuP_setRegion(gMpuConfig.numRegions, transfer_buffer(0), MpuP_RegionSize_256K, &attrs);
#ifndef NETBOOT_RX_LAB
        if (mmc1Boot(pins) && !(pins & RAW_MODE)) {
            card = sd_open() != 0;
            if (card) sd_info();
            else {
                sd_close();
                report_log('E', "MMC1 initialization or netboot layout check failed");
            }
        } else report_log('E', "Expected MMC1 filesystem boot");
#endif
    } else {
        ddrReady = false;
        report_log('E', "MCU SRAM or MPU setup failed");
    }
    if (ddrReady)
        report_log('I', "RX buffer: %u MiB, %u descriptors", POOL_BYTES >> 20, RX_COUNT);
#ifndef NETBOOT_RX_LAB
    if (!card) report_log('W', "Console only");
#endif
    report_end();
#ifndef NETBOOT_RX_LAB
    if (card) bootMenu();
#endif
    xTaskNotifyGive(cli);
    for (;;) {
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
        run(command);
        xTaskNotifyGive(cli);
    }
}

int main(void)
{
    if (Bootloader_socWaitForFWBoot() || Bootloader_socOpenFirewalls()) return 1;
    System_init();
    /* The SBL entry enables ATCM. Use its actual local base, leaving the
     * low 4 KiB (including vectors) alone. Initialize whole ECC words. */
    uint32_t atcm;
    __asm__ volatile ("mrc p15, 0, %0, c9, c1, 1" : "=r"(atcm));
    uint32_t base = atcm & 0xfffff000U;
    if (!(atcm & 1) || (base && base != CSL_WKUP_R5FSS0_CORE0_ATCM_BASE)) return 1;
    taskBase = base + 4096;
    static const struct { TaskFunction_t entry; const char *name; unsigned words, priority; } tasks[] = {
        /* Start the next DMA before draining another Ethernet burst. Both
         * workers sleep on completion IRQs; RX can absorb the short delay. */
        {rxTask,"rx",1024,3}, {hashTask,"hash",768,5}, {sdTask,"sd",1280,4},
        {managerTask,"manager",2048,2}, {cliTask,"cli",768,1}, {monitorTask,"monitor",1280,1}
    };
    for (unsigned i = 0; i < (32768 - 4096) / 8; ++i)
        ((volatile uint64_t *)(uintptr_t)taskBase)[i] = 0;
    consoleLock = xSemaphoreCreateMutexStatic(&lock);
    pipeline_init();
    StackType_t *stack = (StackType_t *)(uintptr_t)taskBase;
    for (unsigned i = 0; i < sizeof(tasks)/sizeof(*tasks); ++i) {
        if ((uintptr_t)(stack + tasks[i].words) > base + 32768U) return 1;
        TaskHandle_t h = xTaskCreateStatic(tasks[i].entry, tasks[i].name, tasks[i].words,
                                           NULL, tasks[i].priority, stack, &controls[i]);
        if (!h) return 1;
        if (tasks[i].entry == cliTask) cli = h;
        stack += tasks[i].words;
    }
    vTaskStartScheduler();
    return 1;
}
