#include "ti_drivers_config.h"
#include "ti_drivers_open_close.h"
#include "ti_board_config.h"
#include "ti_board_open_close.h"
#include "FreeRTOS.h"
#include "task.h"
#include "boot_profile.h"
#include "application.h"
#include "console.h"
#include "header-uart.h"
#include "gtc_time.h"
#include <drivers/device_manager/sciserver_tirtos.h>
#include <drivers/device_manager/sciclient.h>
#include "rtosprint.h"

/* Keep TI's startup task priority and 16 KiB static stack. */
static StaticTask_t mainTask;
static StackType_t mainStack[16384 / sizeof(StackType_t)] __attribute__((aligned(32)));
static uint8_t highStack[4096] __attribute__((aligned(32)));
static uint8_t lowStack[4096] __attribute__((aligned(32)));

static void startApplication(void *args)
{
    (void)args;
    wkup.taskStart = gtcCount();
    configureHeaderUart();
    Drivers_open();
    consoleInit();
    wkup.uartReady = gtcCount();

    /* Initialize above SCI Server's workers (30/29 on J722S). Once their
     * interrupts are installed, they must preempt any application work. */
    Sciserver_TirtosCfgPrms_t server = {
        .hiTaskStack = highStack,
        .loTaskStack = lowStack,
        .taskStackSize = sizeof(highStack),
    };
    if (Board_driversOpen() != SystemP_SUCCESS ||
        Sciserver_tirtosInitPrms_Init(&server) != SystemP_SUCCESS ||
        Sciserver_tirtosInit(&server) != SystemP_SUCCESS) {
        rtosPrintf("@ERROR WKUP device manager initialization failed\r\n");
        consoleFlush();
        DebugP_assertNoLog(0);
    }
    wkup.serverReady = gtcCount();
    vTaskPrioritySet(NULL, configMAX_PRIORITIES - 4);
    if (Sciclient_abiCheck() != SystemP_SUCCESS) {
        rtosPrintf("@ERROR System firmware ABI mismatch\r\n");
        consoleFlush();
        DebugP_assertNoLog(0);
    }
    applicationMain();
    /* Keep SCI Server, IPC and UART alive after deleting only this task. */
    vTaskDelete(NULL);
}

int main(void)
{
    wkup.main = gtcCount();
    System_init();
    Board_init();
    wkup.systemReady = gtcCount();
    TaskHandle_t task = xTaskCreateStatic(startApplication, "freertos_main",
        sizeof(mainStack) / sizeof(mainStack[0]), NULL, configMAX_PRIORITIES - 1,
        mainStack, &mainTask);
    configASSERT(task != NULL);
    vTaskStartScheduler();
    DebugP_assertNoLog(0);
    return 0;
}
