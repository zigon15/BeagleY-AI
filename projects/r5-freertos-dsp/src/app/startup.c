#include "ti_drivers_config.h"
#include "ti_dpl_config.h"
#include "ti_drivers_open_close.h"
#include "ti_board_config.h"
#include "ti_board_open_close.h"
#include "FreeRTOS.h"
#include "task.h"
#include "boot_profile.h"
#include "application.h"
#include "console.h"
#include "console-uart.h"
#include "gtc_time.h"
#include <drivers/device_manager/sciserver_tirtos.h>
#include <drivers/device_manager/sciclient.h>
#include "rtosprint.h"

/* Keep TI's startup task priority and 16 KiB static stack. */
static StaticTask_t mainTask;
static StackType_t mainStack[16384 / sizeof(StackType_t)] __attribute__((aligned(32)));
static uint8_t highStack[4096] __attribute__((aligned(32)));
static uint8_t lowStack[4096] __attribute__((aligned(32)));

/* SysConfig's System_init() serializes IPC behind the entire local PM/RM
 * setup. The mailbox only needs the DPL. Keep the generated pinmux, UART
 * and clock setup in their original order after SCI becomes available. */
void PowerClock_init(void);
void Pinmux_init(void);
void Drivers_uartInit(void);

static void startApplication(void *args)
{
    (void)args;
    int32_t status = Sciclient_direct_init();
    DebugP_assertNoLog(status == SystemP_SUCCESS);
    CycleCounterP_init(SOC_getSelfCpuClk());
    PowerClock_init();
    Pinmux_init();
    Drivers_uartInit();
    Board_init();
    configureConsoleUart();
    Drivers_open();
    consoleInit();
    wkup.uartReady = gtcCount();

    /* Initialize above SCI Server's workers (30/29 on J722S). Once their
     * interrupts are installed, they must preempt any application work. */
    vTaskPrioritySet(NULL, configMAX_PRIORITIES - 1);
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
    wkup.servicesReady = gtcCount();
    applicationMain();
    /* Keep SCI Server, IPC and UART alive after deleting only this task. */
    vTaskDelete(NULL);
}

int main(void)
{
    wkup.main = gtcCount();
    Dpl_init();
    IpcNotify_Params ipc;
    IpcNotify_Params_init(&ipc);
    ipc.selfCoreId = CSL_CORE_ID_WKUP_R5FSS0_0;
    ipc.numCores = 1;
    ipc.coreIdList[0] = CSL_CORE_ID_C75SS0_0;
    int32_t status = IpcNotify_init(&ipc);
    DebugP_assertNoLog(status == SystemP_SUCCESS);
    wkup.systemReady = gtcCount();
    TaskHandle_t task = xTaskCreateStatic(startApplication, "freertos_main",
        sizeof(mainStack) / sizeof(mainStack[0]), NULL, configMAX_PRIORITIES - 2,
        mainStack, &mainTask);
    configASSERT(task != NULL);
    BaseType_t created = xTaskCreate(firstVectorSum, "first_sum", configMINIMAL_STACK_SIZE,
                                    task, configMAX_PRIORITIES - 1, NULL);
    configASSERT(created == pdPASS);
    vTaskStartScheduler();
    DebugP_assertNoLog(0);
    return 0;
}
