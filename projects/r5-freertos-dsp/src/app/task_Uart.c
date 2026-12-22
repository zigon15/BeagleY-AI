#include "task_Uart.h"
#include "application.h"
#include "task_Monitor.h"
#include "console.h"
#include "rtosprint.h"
#include "ti_drivers_open_close.h"
#include <kernel/dpl/SemaphoreP.h>
#include "FreeRTOS.h"
#include "task.h"

enum { RTOS_PRIO_UART = 2 };

/* Same AM67 DEVSTAT fields as projects/netboot/src/bootstrap/main.c. */
#define PRIMARY_MASK (0xfU << 3)
#define MMCSD_BOOT   (8U << 3)
#define MMC1_PORT    (1U << 9)
#define RAW_MODE     (1U << 7)

static SemaphoreP_Object rxDone;
static bool rxValid;

/* SysConfig RX callback. Buffered input can complete inside UART_read(), which
 * clears count before returning. SemaphoreP_post handles both task and IRQ context. */
void task_Uart_RxDone(UART_Handle uart, UART_Transaction *rx)
{
    (void)uart;
    rxValid = rx->status == UART_TRANSFER_STATUS_SUCCESS && rx->count == 1;
    SemaphoreP_post(&rxDone);
}

static uint32_t devstat(void)
{
    return CSL_REG32_RD(CSL_WKUP_CTRL_MMR0_CFG0_BASE + CSL_WKUP_CTRL_MMR_CFG0_MAIN_DEVSTAT);
}

static void restart(bool manager)
{
    if (manager) {
        uint32_t pins = devstat();
        if ((pins & (PRIMARY_MASK | MMC1_PORT | RAW_MODE)) != (MMCSD_BOOT | MMC1_PORT | RAW_MODE)) {
            rtosPrintf("@WARN Boot Manager requires a netboot SD card; press r to restart\r\n");
            return;
        }
        /* Return to the active FAT partition, preserving the other boot pins. */
        SOC_setDevStat(pins & ~RAW_MODE);
        __asm__ volatile ("dsb sy" ::: "memory");
        if (devstat() != (pins & ~RAW_MODE)) {
            rtosPrintf("@ERROR Could not select Boot Manager in DEVSTAT\r\n");
            return;
        }
    }

    rtosPrintf("@INFO Warm reset -> %s\r\n", manager ? "Boot Manager" : "firmware");
    vTaskSuspendAll();
    consoleFlush();
    SOC_generateSwWarmResetMcuDomain();
    xTaskResumeAll();
    vTaskDelay(pdMS_TO_TICKS(1000));
    rtosPrintf("@ERROR Warm reset did not take effect\r\n");
}

static void taskUart(void *args)
{
    UART_Handle uart = args;
    rtosPrintf("@INFO UART: [m/a] Boot Manager  [r] Restart  [v] Run C75  [p] Toggle periodic reports\r\n");
    for (;;) {
        uint8_t key;
        UART_Transaction rx;
        UART_Transaction_init(&rx);
        rx.buf = &key;
        rx.count = 1;
        /* Arming callback RX also updates IER. Don't race the TX IRQ's RMW. */
        taskENTER_CRITICAL();
        int32_t status = UART_read(uart, &rx);
        taskEXIT_CRITICAL();
        if (status != SystemP_SUCCESS) {
            rtosPrintf("@ERROR Could not arm UART input; retrying\r\n");
            vTaskDelay(pdMS_TO_TICKS(1000));
            continue;
        }
        SemaphoreP_pend(&rxDone, SystemP_WAIT_FOREVER);
        if (!rxValid)
            continue;
        if (key == 'r' || key == 'm' || key == 'a')
            restart(key != 'r');
        if (key == 'v')
            repeatVectorSum();
        if (key == 'p')
            task_Monitor_Toggle();
    }
}

int task_Uart_Start(void)
{
    UART_Handle uart = gUartHandle[CONFIG_CONSOLE_UART];
    if (!uart || SemaphoreP_constructBinary(&rxDone, 0) != SystemP_SUCCESS)
        return 1;
    if (xTaskCreate(taskUart, "uart", configMINIMAL_STACK_SIZE, uart, RTOS_PRIO_UART, NULL) != pdPASS) {
        SemaphoreP_destruct(&rxDone);
        return 1;
    }
    return 0;
}
