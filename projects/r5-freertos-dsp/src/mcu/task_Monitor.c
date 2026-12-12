#include "task_Monitor.h"
#include "rtosprint.h"
#include "tickless.h"
#include "FreeRTOS.h"
#include "task.h"
#include <kernel/nortos/dpl/common/printf.h>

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
static TaskHandle_t monitor;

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

static void reportTasks(void)
{
    TaskStatus_t tasks[MONITOR_MAX_TASKS];
    configRUN_TIME_COUNTER_TYPE total = 0;
    UBaseType_t count = uxTaskGetSystemState(tasks, MONITOR_MAX_TASKS, &total);
    if (!count) {
        rtosPrintf("@TASK RTOS monitor:\r\n-{E} Task snapshot exceeds capacity\r\n-COMPLETE\r\n\r\n");
        previousCount = 0;
        return;
    }

    configRUN_TIME_COUNTER_TYPE elapsed = total - previousTotal;
    char rows[MONITOR_MAX_TASKS * 64 + 1];
    size_t used = 0;
    for (UBaseType_t i = 0; i < count; ++i) {
        const TaskStatus_t *task = &tasks[i];
        unsigned words = task->usStackHighWaterMark;
        const char *status = words < 16 ? "OVERFLOW?" : words < 32 ? "LOW" : "OK";
        char cpu[16] = " --";
        /* Tasks can move between lists, and new tasks can reuse old handles. */
        for (UBaseType_t j = 0; j < previousCount; ++j) {
            if (elapsed && previous[j].number == task->xTaskNumber) {
                configRUN_TIME_COUNTER_TYPE delta = task->ulRunTimeCounter - previous[j].ticks;
                unsigned tenths = delta * 1000 / elapsed;
                snprintf(cpu, sizeof(cpu), "%2u.%u%%", tenths / 10, tenths % 10);
                break;
            }
        }
        int n = snprintf(rows + used, sizeof(rows) - used, "%-12.12s %-6c %-6u %-12u %-5s %s\r\n",
                         task->pcTaskName, stateChar(task->eCurrentState), (unsigned)task->uxCurrentPriority,
                         (unsigned)(words * sizeof(StackType_t)), status, cpu);
        if (n < 0 || (size_t)n >= sizeof(rows) - used) {
            rtosPrintf("@TASK RTOS monitor:\r\n-{E} Report too long\r\n-COMPLETE\r\n\r\n");
            return;
        }
        used += (size_t)n;
    }

    for (UBaseType_t i = 0; i < count; ++i)
        previous[i] = (RuntimeSnapshot){tasks[i].xTaskNumber, tasks[i].ulRunTimeCounter};
    previousCount = count;
    previousTotal = total;

    rtosPrintf("@TASK RTOS monitor:\r\n" RULE
               " HEAP: MinEverFree: %u Bytes | CurrentFree: %u Bytes\r\n" RULE
               "Task         State  Prio   MinFree(B)   OK?   CPU%%\r\n" RULE
               "%s" RULE "-COMPLETE\r\n\r\n",
               (unsigned)xPortGetMinimumEverFreeHeapSize(), (unsigned)xPortGetFreeHeapSize(), rows);
}

static void taskMonitor(void *args)
{
    (void)args;
    const TickType_t period = pdMS_TO_TICKS(RTOS_MONITOR_PERIOD_MS);
    bool reporting = true;
    TickType_t last = xTaskGetTickCount();
    for (;;) {
        TickType_t elapsed = xTaskGetTickCount() - last;
        TickType_t wait = elapsed < period ? period - elapsed : 0;
        uint32_t toggles = ulTaskNotifyTake(pdTRUE, reporting ? wait : portMAX_DELAY);
        if (toggles) {
            if (toggles & 1U)
                reporting = !reporting;
            rtosPrintf("@INFO Periodic reports %s [p] toggle\r\n", reporting ? "enabled" : "paused");
            last = xTaskGetTickCount();
            continue;
        }
        last += period;
        reportTasks();
        ticklessReport();
    }
}

int task_Monitor_Start(void)
{
    return xTaskCreate(taskMonitor, "monitor", 2 * configMINIMAL_STACK_SIZE, NULL,
                       RTOS_PRIO_MONITOR, &monitor) == pdPASS ? 0 : 1;
}

void task_Monitor_Toggle(void)
{
    if (monitor)
        xTaskNotifyGive(monitor);
}
