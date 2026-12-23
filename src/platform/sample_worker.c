#include "sample.h"
#include "ti_drivers_config.h"
#include "ti_board_config.h"
#include "FreeRTOS.h"
#include "task.h"
#ifdef BUILD_MCU_R5
#include "ti_drivers_open_close.h"
#endif

static void work(void *arg)
{
    (void)arg;
#ifdef BUILD_MCU_R5
    portTASK_USES_FLOATING_POINT();
    Drivers_open();
#endif
    if (MAILBOX->abi == PLATFORM_ABI && startMonitor()) sampleWorker();
    MAILBOX->state = 2;
    ++MAILBOX->errors;
    vTaskDelete(NULL);
}

int main(void)
{
    static StaticTask_t task;
    static StackType_t stack[65536/sizeof(StackType_t)] __attribute__((aligned(8192)));
    while (!MAILBOX->services) {}
    barrier();
    System_init();
    Board_init();
    TaskHandle_t h = xTaskCreateStatic(work,"worker",sizeof(stack)/sizeof(*stack),NULL,4,stack,&task);
    configASSERT(h);
    vTaskStartScheduler();
    return 1;
}
