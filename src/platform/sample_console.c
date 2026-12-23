#include "sample.h"
#include "ti_drivers_config.h"
#include "ti_board_config.h"
#include "ti_board_open_close.h"
#include "console-uart.h"
#include "FreeRTOS.h"
#include "task.h"
#include "gtc_time.h"
#include "boot.h"
#include "rtosprint.h"
#ifdef PLATFORM_DSS1
#include "display_uart.h"
#endif
#include <drivers/device_manager/sciserver_tirtos.h>
#include <drivers/device_manager/sciclient.h>
#include <kernel/dpl/SemaphoreP.h>
#include <kernel/dpl/ClockP.h>

static void executeCommand(const char *command);
#define print rtosPrintf
#include "r5-line.inc"

static SemaphoreP_Object rxDone;
static volatile bool valid;
static uint8_t hi[4096] __attribute__((aligned(32)));
static uint8_t lo[4096] __attribute__((aligned(32)));

void cliRxDone(UART_Handle uart, UART_Transaction *rx)
{
    (void)uart;
    valid = rx->status == UART_TRANSFER_STATUS_SUCCESS && rx->count == 1;
    SemaphoreP_post(&rxDone);
}

static void resetBoard(void)
{
    const uintptr_t address = CSL_WKUP_CTRL_MMR0_CFG0_BASE + CSL_WKUP_CTRL_MMR_CFG0_MAIN_DEVSTAT;
    uint32_t pins = CSL_REG32_RD(address), next;
    if (!bootManagerPins(pins,&next)) {
        rtosPrintf("@WARN Reset requires raw MMC1 Boot Manager mode\r\n");
        return;
    }
    SOC_setDevStat(next);
    __asm__ volatile ("dsb sy" ::: "memory");
    if (CSL_REG32_RD(address) == next) {
        rtosPrintf("@INFO Warm reset to Boot Manager\r\n");
        UART_flushTxFifo(gUartHandle[CONFIG_CONSOLE_UART]);
        vTaskSuspendAll();
        SOC_generateSwWarmResetMcuDomain();
        xTaskResumeAll();
        vTaskDelay(pdMS_TO_TICKS(1000));
    }
    SOC_setDevStat(pins);
    rtosPrintf("@ERROR Reset failed\r\n");
}

static void executeCommand(const char *command)
{
    if (!strcmp(command,"monitor")) reportMonitors();
    else if (!strcmp(command,"reset")) resetBoard();
    else if (!strcmp(command,"help") || !strcmp(command,"?"))
        rtosPrintf("@INFO " SAMPLE_TITLE ":\r\n"
                   "-{I} help, status, stats, monitor, reset, bench, profile\r\n"
                   "-{I} Up/Down history, Left/Right, Home/End, Backspace/Delete, Ctrl+U/C\r\n"
                   "-COMPLETE\r\n\r\n");
    else if (!strcmp(command,"status") || !strcmp(command,"stats"))
        rtosPrintf("@INFO " SAMPLE_TITLE ": state %u, count %u, errors %u, last %u us, value %08x\r\n",
                   MAILBOX->state,MAILBOX->count,MAILBOX->errors,MAILBOX->lastUs,MAILBOX->signature);
    else if (!strcmp(command,"bench") || !strcmp(command,"profile")) {
        if (MAILBOX->state != 1 || MAILBOX->done != MAILBOX->request) {
            rtosPrintf("@WARN Worker unavailable or busy\r\n");
            return;
        }
        unsigned ticket = ++MAILBOX->request;
        TickType_t start = xTaskGetTickCount();
        while (MAILBOX->done != ticket && MAILBOX->state == 1 &&
               xTaskGetTickCount()-start < pdMS_TO_TICKS(10000)) vTaskDelay(pdMS_TO_TICKS(10));
        barrier();
        if (MAILBOX->done != ticket) rtosPrintf("@ERROR Benchmark interrupted\r\n");
        else rtosPrintf("@TASK " SAMPLE_TITLE " benchmark:\r\n"
                        "-{I} " SAMPLE_METRIC ": %u us, %u successful\r\n-COMPLETE\r\n\r\n",
                        MAILBOX->benchUs,MAILBOX->matches);
    } else rtosPrintf("@WARN Unknown command; type help\r\n");
}

static void console(void *arg)
{
    (void)arg;
    portTASK_USES_FLOATING_POINT();
    configureConsoleUart();
    Drivers_uartOpen();
    Sciserver_TirtosCfgPrms_t server = {.hiTaskStack=hi,.loTaskStack=lo,.taskStackSize=sizeof(hi)};
    if (MAILBOX->abi != PLATFORM_ABI || Board_driversOpen() ||
        Sciserver_tirtosInitPrms_Init(&server) || Sciserver_tirtosInit(&server) ||
        Sciclient_abiCheck() || SemaphoreP_constructBinary(&rxDone,0) || !startMonitor()) {
        rtosPrintf("@ERROR Platform initialization failed\r\n");
        vTaskDelete(NULL);
        return;
    }
    sampleStart();
    barrier();
    MAILBOX->services = 1;
    TickType_t start = xTaskGetTickCount();
    while (!MAILBOX->state && xTaskGetTickCount()-start < pdMS_TO_TICKS(3000))
        vTaskDelay(pdMS_TO_TICKS(10));
    if (MAILBOX->state == 1)
        rtosPrintf("@INFO " SAMPLE_TITLE " ready\r\n" R5_PROMPT);
    else
        rtosPrintf("@WARN " SAMPLE_TITLE " worker state %u\r\n" R5_PROMPT,MAILBOX->state);
    for (;;) {
        uint8_t ch;
        UART_Transaction rx;
        UART_Transaction_init(&rx);
        rx.buf = &ch;
        rx.count = 1;
        taskENTER_CRITICAL();
        int32_t rc = UART_read(gUartHandle[CONFIG_CONSOLE_UART],&rx);
        taskEXIT_CRITICAL();
        if (rc) {
            vTaskDelay(pdMS_TO_TICKS(100));
            continue;
        }
#ifdef PLATFORM_DSS1
        displayWaitForInput(&rxDone,&MAILBOX->display,R5_PROMPT,line,used-cursor);
#else
        SemaphoreP_pend(&rxDone,SystemP_WAIT_FOREVER);
#endif
        if (valid) consoleInput(ch);
        else overflow = true;
    }
}

int main(void)
{
    static StaticTask_t task;
    static StackType_t stack[4096] __attribute__((aligned(32)));
    System_init();
    Board_init();
    TaskHandle_t h = xTaskCreateStatic(console,"cli",4096,NULL,2,stack,&task);
    configASSERT(h);
    vTaskStartScheduler();
    return 1;
}
