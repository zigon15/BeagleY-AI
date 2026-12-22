#include "FreeRTOS.h"
#include "task.h"
#include "pipeline.h"
#include <kernel/nortos/dpl/common/printf.h>

#ifndef RTOS_MONITOR_PERIOD_MS
#define RTOS_MONITOR_PERIOD_MS 4000
#endif
#define RULE "----------------------------------------------------------\r\n"
static TaskHandle_t worker, requester;

/* All tasks are static. Match by handle because ready list order changes.
 * Yield before the first sample to charge prior work to the manager. */
void cpuSample(bool start)
{
    static TaskStatus_t sample[MAX_TASKS];
    static uint64_t before[MAX_TASKS], previous;
    static TaskHandle_t handles[MAX_TASKS];
    if (start) taskYIELD();
    uint64_t total;
    unsigned n = uxTaskGetSystemState(sample, MAX_TASKS, &total);
    if (!n) return;
    if (start) {
        previous = total;
        for (unsigned i = 0; i < n; ++i) {
            unsigned j = 0;
            while (j < MAX_TASKS && handles[j] && handles[j] != sample[i].xHandle) ++j;
            if (j == MAX_TASKS) continue;
            handles[j] = sample[i].xHandle;
            stats.names[j] = sample[i].pcTaskName;
            before[j] = sample[i].ulRunTimeCounter;
        }
    } else {
        stats.cpuTotal += total - previous;
        for (unsigned i = 0; i < n; ++i)
            for (unsigned j = 0; j < MAX_TASKS; ++j)
                if (handles[j] == sample[i].xHandle)
                    stats.runtime[j] += sample[i].ulRunTimeCounter - before[j];
    }
}

void cpuReport(void)
{
    if (!stats.cpuTotal) return;
    char rows[MAX_TASKS * 32 + 1] = "";
    size_t used = 0;
    for (unsigned i = 0; i < MAX_TASKS; ++i) {
        if (!stats.names[i]) continue;
        unsigned v = stats.runtime[i] * 1000 / stats.cpuTotal;
        int n = snprintf(rows + used, sizeof(rows) - used, " %s %u.%u%%",
                         stats.names[i], v / 10, v % 10);
        if (n < 0 || (size_t)n >= sizeof(rows) - used) break;
        used += n;
    }
    rtosPrintf("@TASK Pipeline CPU (worker runs, including ISR time):\r\n"
               "-{I}%s\r\n-COMPLETE\r\n\r\n", rows);
}

void requestMonitor(void)
{
    if (!worker) {
        rtosPrintf("@WARN Monitor not ready\r\n");
        return;
    }
    requester = xTaskGetCurrentTaskHandle();
    xTaskNotifyGive(worker);
    ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
}

void monitorTask(void *arg)
{
    typedef struct { UBaseType_t id; uint64_t runtime; } Sample;
    Sample prev[MAX_TASKS];
    uint64_t previous = 0;
    unsigned saved = 0;
    bool report = false;
    worker = xTaskGetCurrentTaskHandle();
    for (;;) {
        TaskStatus_t tasks[MAX_TASKS];
        uint64_t total = 0;
        unsigned count = uxTaskGetSystemState(tasks, MAX_TASKS, &total);
        if (report) {
            char rows[MAX_TASKS*64+1] = "";
            size_t used = 0;
            for (unsigned i = 0; i < count; ++i) {
                const TaskStatus_t *t = &tasks[i];
                unsigned words = t->usStackHighWaterMark;
                char cpu[16] = "--";
                for (unsigned j = 0; j < saved; ++j) {
                    if (total > previous && prev[j].id == t->xTaskNumber) {
                        unsigned v = (t->ulRunTimeCounter - prev[j].runtime) * 1000 / (total - previous);
                        snprintf(cpu, sizeof(cpu), "%u.%u%%", v/10, v%10);
                        break;
                    }
                }
                int n = snprintf(rows+used, sizeof(rows)-used, "%-12.12s %-6c %-6u %-12u %-5s %s\r\n",
                    t->pcTaskName, t->eCurrentState <= eDeleted ? "RRBSD"[t->eCurrentState] : '?',
                    (unsigned)t->uxCurrentPriority, (unsigned)(words * sizeof(StackType_t)),
                    words < 16 ? "OVERFLOW?" : words < 32 ? "LOW" : "OK", cpu);
                if (n < 0 || (size_t)n >= sizeof(rows)-used) break;
                used += n;
            }
            rtosPrintf("@TASK WKUP RTOS monitor:\r\n" RULE
                       " HEAP: disabled (static allocation only)\r\n" RULE
                       "Task         State  Prio   MinFree(B)   OK?   CPU%%\r\n" RULE
                       "%s" RULE "-COMPLETE\r\n\r\n",
                       count ? rows : "-{E} Task snapshot failed\r\n");
        }
        for (unsigned i = 0; i < count; ++i)
            prev[i] = (Sample){tasks[i].xTaskNumber, tasks[i].ulRunTimeCounter};
        saved = count;
        previous = total;
        if (report) xTaskNotifyGive(requester);
        report = ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(RTOS_MONITOR_PERIOD_MS)) != 0;
    }
}
