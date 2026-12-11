#include <string.h>
#include "ti_drivers_config.h"
#include "ti_drivers_open_close.h"
#include "ti_board_open_close.h"
#include <drivers/bootloader.h>
#include <kernel/dpl/CacheP.h>
#include "mailbox.h"

/* Must match the signing address and the SBL linker script's APPIMAGE region. */
static uint8_t image[4 * 1024 * 1024] __attribute__((aligned(128), section(".bss.filebuf")));

static void require(int success)
{
    if (!success) {
        DebugP_log("SD boot failed\r\n");
        for (;;) {}
    }
}

int main(void)
{
    Bootloader_socWaitForFWBoot();
    require(Bootloader_socOpenFirewalls() == SystemP_SUCCESS);
    System_init();
    Drivers_open();
    DebugP_log("BeagleY-AI: loading RTOS firmware from SD\r\n");
    require(Board_driversOpen() == SystemP_SUCCESS);

    FF_FILE *file = ff_fopen("/sd0/app", "rb");
    require(file != NULL);
    size_t size = ff_filelength(file);
    require(size > 0 && size <= sizeof(image));
    require(ff_fread(image, 1, size, file) == size);
    ff_fclose(file);

    Bootloader_Params params;
    Bootloader_Params_init(&params);
    params.memArgsAppImageBaseAddr = (uintptr_t)image;
    Bootloader_Handle loader = Bootloader_open(CONFIG_BOOTLOADER_SD_SBL, &params);
    require(loader != NULL);
    ((Bootloader_Config *)loader)->scratchMemPtr = image;
    Bootloader_BootImageInfo info;
    Bootloader_BootImageInfo_init(&info);
    require(Bootloader_parseMultiCoreAppImage(loader, &info) == SystemP_SUCCESS);

    memset((void *)MAILBOX_ADDRESS, 0, sizeof(struct mailbox));
    CacheP_wbInv((void *)MAILBOX_ADDRESS, sizeof(struct mailbox), CacheP_TYPE_ALLD);
    const uint32_t cores[] = {CSL_CORE_ID_MCU_R5FSS0_0, CSL_CORE_ID_C75SS0_0};
    for (unsigned i = 0; i < 2; ++i) {
        uint32_t id = cores[i];
        require(Bootloader_isCorePresent(loader, id));
        info.cpuInfo[id].clkHz = Bootloader_socCpuGetClkDefault(id);
        require(Bootloader_loadCpu(loader, &info.cpuInfo[id]) == SystemP_SUCCESS);
    }
    uint32_t dm = CSL_CORE_ID_WKUP_R5FSS0_0;
    require(Bootloader_isCorePresent(loader, dm));
    info.cpuInfo[dm].clkHz = Bootloader_socCpuGetClkDefault(dm);
    require(Bootloader_loadSelfCpu(loader, &info.cpuInfo[dm]) == SystemP_SUCCESS);
    require(Bootloader_runCpu(loader, &info.cpuInfo[CSL_CORE_ID_C75SS0_0]) == SystemP_SUCCESS);
    /* Finish transmitting before FreeRTOS takes over the same UART. */
    UART_flushTxFifo(gUartHandle[CONFIG_HEADER_UART]);
    Drivers_uartClose();
    if (Bootloader_runCpu(loader, &info.cpuInfo[CSL_CORE_ID_MCU_R5FSS0_0]) != SystemP_SUCCESS) {
        Drivers_uartOpen();
        require(0);
    }

    Bootloader_close(loader);
    Board_driversClose();
    Drivers_close();
    Dpl_deinit();
    Bootloader_JumpSelfCpu();  /* Transfer WKUP R5 to TI's device manager. */
    return 0;
}
