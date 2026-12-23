#ifdef PLATFORM_SAMPLE
#include "sample.h"
#else
#include "ipc.h"
#endif
#include "rtosprint.h"
#include "FreeRTOS.h"
#include "task.h"
#include <kernel/dpl/SemaphoreP.h>
#include <kernel/nortos/dpl/common/printf.h>
#ifdef BUILD_C75X
#include "gtc_time.h"
#endif

enum {
    RTOS_MONITOR_PERIOD_MS = 4000,
    RTOS_PRIO_MONITOR = 1,
    MONITOR_MAX_TASKS = 12,
};
#define RULE "----------------------------------------------------------\r\n"

typedef struct {
    UBaseType_t number;
    configRUN_TIME_COUNTER_TYPE ticks;
} RuntimeSnapshot;

static RuntimeSnapshot previous[MONITOR_MAX_TASKS];
static UBaseType_t previousCount;
static configRUN_TIME_COUNTER_TYPE previousTotal;
static SemaphoreP_Object request;
static bool started;
static volatile TickType_t lastSample, lastCpu;

static TickType_t monitorTime(void)
{
#ifdef BUILD_C75X
    /* TIDL masks DSP interrupts during execution. Its RTOS tick may fall
     * behind the other cores, so sample against elapsed wall time. */
    return (TickType_t)(gtcToUsec(gtcCount(),gtcFrequency()) / 1000U);
#else
    return xTaskGetTickCount();
#endif
}

#if defined(BUILD_C75X)
#define report (MAILBOX->ai.report)
#define ready (MAILBOX->ai.reportReady)
#define CORE "C75"
#elif defined(BUILD_MCU_R5)
#define report (MAILBOX->report)
#define ready (MAILBOX->reportReady)
#define CORE "MCU"
#define CPU_INDEX CPU_MCU
#define MAIN_TASK "render"
#define AUX_TASK "camera"
#else
static char report[sizeof(MAILBOX->report)];
static volatile uint32_t ready;
#define CORE "WKUP"
#define CPU_INDEX CPU_WKUP
#define MAIN_TASK "plot"
#define AUX_TASK "cli"
#endif

static char stateChar(eTaskState state)
{
    switch (state) {
    case eRunning:
    case eReady:     return 'R';
    case eBlocked:   return 'B';
    case eSuspended: return 'S';
    case eDeleted:   return 'D';
    default:         return '?';
    }
}

static void sampleTasks(bool format)
{
    TaskStatus_t tasks[MONITOR_MAX_TASKS];
    configRUN_TIME_COUNTER_TYPE total = 0;
    UBaseType_t count = uxTaskGetSystemState(tasks, MONITOR_MAX_TASKS, &total);
    if (!count) {
        if (format)
            snprintf(report, sizeof(report), "@TASK " CORE " RTOS monitor:\r\n"
                     "-{E} Task snapshot exceeds capacity\r\n-COMPLETE\r\n\r\n");
        previousCount = 0;
        return;
    }

    configRUN_TIME_COUNTER_TYPE elapsed = total - previousTotal;
    char rows[MONITOR_MAX_TASKS * 64 + 1];
    size_t used = 0;
    for (UBaseType_t i = 0; format && i < count; ++i) {
        const TaskStatus_t *task = &tasks[i];
        unsigned words = task->usStackHighWaterMark;
        const char *status = words < 16 ? "OVERFLOW?" : words < 32 ? "LOW" : "OK";
        char cpu[16] = " --";
        /* Tasks can move between lists, and new tasks can reuse old handles. */
        for (UBaseType_t j = 0; j < previousCount; ++j) {
            if (elapsed && previous[j].number == task->xTaskNumber) {
                configRUN_TIME_COUNTER_TYPE delta = task->ulRunTimeCounter - previous[j].ticks;
                unsigned tenths = (uint64_t)delta * 1000 / elapsed;
                snprintf(cpu, sizeof(cpu), "%2u.%u%%", tenths / 10, tenths % 10);
                break;
            }
        }
        int n = snprintf(rows + used, sizeof(rows) - used, "%-12.12s %-6c %-6u %-12u %-5s %s\r\n",
                         task->pcTaskName, stateChar(task->eCurrentState), (unsigned)task->uxCurrentPriority,
                         (unsigned)(words * sizeof(StackType_t)), status, cpu);
        if (n < 0 || (size_t)n >= sizeof(rows) - used) {
            snprintf(report, sizeof(report), "@TASK " CORE " RTOS monitor:\r\n"
                     "-{E} Report too long\r\n-COMPLETE\r\n\r\n");
            return;
        }
        used += (size_t)n;
    }

    for (UBaseType_t i = 0; i < count; ++i)
        previous[i] = (RuntimeSnapshot){tasks[i].xTaskNumber, tasks[i].ulRunTimeCounter};
    previousCount = count;
    previousTotal = total;

    if (!format)
        return;
    snprintf(report, sizeof(report), "@TASK " CORE " RTOS monitor:\r\n" RULE
               " HEAP: MinEverFree: %u Bytes | CurrentFree: %u Bytes\r\n" RULE
               "Task         State  Prio   MinFree(B)   OK?   CPU%%\r\n" RULE
               "%s" RULE "-COMPLETE\r\n\r\n",
               (unsigned)xPortGetMinimumEverFreeHeapSize(), (unsigned)xPortGetFreeHeapSize(), rows);
}

/* The two named application tasks live for the entire scheduler session.
 * Read just their counters and idle time. The monitor itself is running,
 * so all three counters include their most recent switch-out. */
static void sampleCpu(void)
{
#ifndef PLATFORM_SAMPLE
#if defined(BUILD_C75X)
    /* The C75 port uses 32-bit counters. Subtract before widening. */
    static uint32_t total, idle;
    static bool primed;
    if (!monitorFeedEnabled()) {
        primed = false;
        return;
    }
    uint32_t now = portGET_RUN_TIME_COUNTER_VALUE();
    uint32_t rest = ulTaskGetIdleRunTimeCounter();
    if (primed && now != total)
        cpuPublish(&MAILBOX->ai.cpu,(CpuSample){monitorTime()*1000U,now-total,rest-idle,0,0});
    total = now;
    idle = rest;
    primed = true;
#else
    static TaskHandle_t mainTask, auxTask;
    static CpuCounters previousCpu;
    static bool primed;
    if (!monitorFeedEnabled()) {
        primed = false;
        return;
    }
    if (!mainTask) mainTask = xTaskGetHandle(MAIN_TASK);
    if (!auxTask) auxTask = xTaskGetHandle(AUX_TASK);
    if (!mainTask || !auxTask) return;
    /* A task switch could tear a 64-bit counter on the 32-bit R5F. */
    taskENTER_CRITICAL();
    CpuCounters now = {
        .total=portGET_RUN_TIME_COUNTER_VALUE(),
        .idle=ulTaskGetIdleRunTimeCounter(),
        .main=ulTaskGetRunTimeCounter(mainTask),
        .aux=ulTaskGetRunTimeCounter(auxTask)
    };
    taskEXIT_CRITICAL();
    CpuSample sample;
    if (primed && cpuDelta(previousCpu,now,&sample))
        cpuPublish(&MAILBOX->cpu[CPU_INDEX],sample);
    previousCpu = now;
    primed = true;
#endif
#endif
}

static void taskMonitor(void *args)
{
    (void)args;
    const TickType_t period = pdMS_TO_TICKS(RTOS_MONITOR_PERIOD_MS);
    const TickType_t graph = pdMS_TO_TICKS(CPU_PERIOD_MS);
    sampleTasks(false);
    lastCpu = lastSample = monitorTime();
    for (;;) {
        /* A CLI wake must neither shorten a graph interval nor reset its
         * baseline. Keep the full task/stack scan on its own schedule. */
        TickType_t now = monitorTime();
        TickType_t age = now-lastCpu;
        TickType_t fullAge = now-lastSample;
        if (age < graph && fullAge < period) {
            TickType_t wait = graph-age;
            if (period-fullAge < wait) wait = period-fullAge;
            SemaphoreP_pend(&request,wait);
        }
        now = monitorTime();
        if (now-lastCpu >= graph) {
            lastCpu = now;
            sampleCpu();
        }
        uint32_t ticket = MAILBOX->reportRequest;
        barrier();
        bool requested = ticket != ready;
        if (requested || now-lastSample >= period) {
            sampleTasks(requested);
            lastSample = monitorTime();
            if (requested) {
                barrier();
                ready = ticket;
            }
        }
    }
}

bool startMonitor(void)
{
    if (SemaphoreP_constructBinary(&request, 0) != SystemP_SUCCESS)
        return false;
#if defined(BUILD_C75X)
    static StackType_t stack[32768/sizeof(StackType_t)] __attribute__((aligned(8192)));
    static StaticTask_t task;
    started = xTaskCreateStatic(taskMonitor,"monitor",sizeof(stack)/sizeof(stack[0]),NULL,
                                RTOS_PRIO_MONITOR,stack,&task) != NULL;
#else
    started = xTaskCreate(taskMonitor, "monitor", 2 * configMINIMAL_STACK_SIZE, NULL,
                          RTOS_PRIO_MONITOR, NULL) == pdPASS;
#endif
    return started;
}

void monitorWake(void)
{
    if (started)
        SemaphoreP_post(&request);
}

#if defined(BUILD_MCU_R5) || defined(BUILD_C75X)
void yieldToMonitor(void)
{
    /* Continuous rendering can keep the low-priority monitor from running
     * indefinitely. Yield a tick only for a due baseline or CLI request. */
    TickType_t now = monitorTime();
    if (MAILBOX->reportRequest != ready ||
        now-lastSample >= pdMS_TO_TICKS(RTOS_MONITOR_PERIOD_MS) ||
        (monitorFeedEnabled() && now-lastCpu >= pdMS_TO_TICKS(CPU_PERIOD_MS)))
        vTaskDelay(1);
}
#endif

#if defined(BUILD_WKUP_R5)
void reportMonitors(void)
{
    uint32_t ticket = ++MAILBOX->reportRequest;
#ifndef PLATFORM_SAMPLE
    notifyMonitor();
    notifyAi();
#endif
    monitorWake();
    TickType_t start = xTaskGetTickCount();
    while ((ready != ticket
#ifdef PLATFORM_MCU
            || MAILBOX->reportReady != ticket
#endif
#ifdef PLATFORM_DSP
            || MAILBOX->ai.reportReady != ticket
#endif
           ) &&
           xTaskGetTickCount() - start < pdMS_TO_TICKS(2000))
        vTaskDelay(1);
    barrier();
    if (ready == ticket)
        rtosPrintf("%s", report);
    else
        rtosPrintf("@WARN WKUP monitor unavailable\r\n");
#ifdef PLATFORM_MCU
    if (MAILBOX->reportReady == ticket)
        rtosPrintf("%s", MAILBOX->report);
    else
        rtosPrintf("@WARN MCU monitor unavailable\r\n");
#endif
#ifdef PLATFORM_DSP
    if (MAILBOX->ai.reportReady == ticket)
        rtosPrintf("%s", MAILBOX->ai.report);
    else
        rtosPrintf("@WARN C75 monitor unavailable\r\n");
#endif
}
#endif
