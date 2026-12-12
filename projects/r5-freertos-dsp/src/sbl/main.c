#include <string.h>
#include "ti_drivers_config.h"
#include "ti_drivers_open_close.h"
#include "ti_board_open_close.h"
#include <drivers/bootloader.h>
#include <kernel/dpl/CacheP.h>
#include "mailbox.h"

/* Must match the signing address and the SBL linker script's APPIMAGE region. */
static uint8_t image[4 * 1024 * 1024] __attribute__((aligned(128), section(".bss.filebuf")));

static void require(int success, const char *stage)
{
    if (!success) {
        DebugP_log("RTOS boot failed: %s\r\n", stage);
        UART_flushTxFifo(gUartHandle[CONFIG_HEADER_UART]);
        for (;;) {}
    }
}

/* SysConfig calls this after Drivers_uartInit and before DDR or SD access. */
int32_t Sbl_initDDR(DDR_Params *params)
{
    Drivers_uartOpen();
    if (!gUartHandle[CONFIG_HEADER_UART])
        for (;;) {}
    DebugP_log("BeagleY-AI RTOS: loading firmware from SD\r\n");
    DebugP_log("LPDDR4: %u Hz, %u handshakes\r\n", (uint32_t)params->clk1Freq, params->fshcount);
    require(DDR_init(params) == SystemP_SUCCESS && DDR_isInitDone(), "DDR init");
    uint64_t rate;
    if (Sciclient_pmGetModuleClkFreq(TISCI_DEV_DDR32SS0, TISCI_DEV_DDR32SS0_DDRSS_DDR_PLL_CLK,
                                    &rate, SystemP_WAIT_FOREVER) == SystemP_SUCCESS)
        DebugP_log("DDR clock readback: %u Hz\r\n", (uint32_t)rate);
    else
        DebugP_log("DDR clock readback unavailable\r\n");
    /* Exercise external memory rather than just reading back the R5 cache. */
    volatile uint8_t *probe = image;
    for (unsigned i = 0; i < 512; ++i)
        probe[i] = (uint8_t)(i ^ (i >> 8) ^ 0xa5U);
    CacheP_wbInv(image, 512, CacheP_TYPE_ALLD);
    for (unsigned i = 0; i < 512; ++i)
        require(probe[i] == (uint8_t)(i ^ (i >> 8) ^ 0xa5U), "DDR readback");
    DebugP_log("DDR: OK\r\n");
    return SystemP_SUCCESS;
}

int main(void)
{
    if (Bootloader_socWaitForFWBoot() != SystemP_SUCCESS ||
        Bootloader_socOpenFirewalls() != SystemP_SUCCESS)
        for (;;) {}
    System_init();
    /* UART is already open. SysConfig mounts the first partition as /sd0. */
    Drivers_mmcsdOpen();
    require(gMmcsdHandle[CONFIG_MMCSD0] != NULL, "MMC1 open");
    Drivers_udmaOpen();
    Drivers_ffOpen();
    require(FF_Mounted(gFFDisks[FF_PARTITION_SD0].pxIOManager), "FAT mount");
    require(Board_driversOpen() == SystemP_SUCCESS, "board drivers");

    FF_FILE *file = ff_fopen("/sd0/app", "rb");
    require(file != NULL, "open /sd0/app");
    size_t size = ff_filelength(file);
    require(size > 0 && size <= sizeof(image), "app size");
    DebugP_log("Loading /sd0/app (%u bytes)\r\n", (unsigned)size);
    require(ff_fread(image, 1, size, file) == size, "read app");
    ff_fclose(file);

    Bootloader_Params params;
    Bootloader_Params_init(&params);
    params.memArgsAppImageBaseAddr = (uintptr_t)image;
    Bootloader_Handle loader = Bootloader_open(CONFIG_BOOTLOADER_SD_SBL, &params);
    require(loader != NULL, "bootloader open");
    ((Bootloader_Config *)loader)->scratchMemPtr = image;
    Bootloader_BootImageInfo info;
    Bootloader_BootImageInfo_init(&info);
    require(Bootloader_parseMultiCoreAppImage(loader, &info) == SystemP_SUCCESS, "parse app");

    memset((void *)MAILBOX_ADDRESS, 0, sizeof(struct mailbox));
    CacheP_wbInv((void *)MAILBOX_ADDRESS, sizeof(struct mailbox), CacheP_TYPE_ALLD);
    const uint32_t cores[] = {CSL_CORE_ID_MCU_R5FSS0_0, CSL_CORE_ID_C75SS0_0};
    for (unsigned i = 0; i < 2; ++i) {
        uint32_t id = cores[i];
        require(Bootloader_isCorePresent(loader, id), "missing application core");
        info.cpuInfo[id].clkHz = Bootloader_socCpuGetClkDefault(id);
        require(Bootloader_loadCpu(loader, &info.cpuInfo[id]) == SystemP_SUCCESS, "load application core");
    }
    uint32_t dm = CSL_CORE_ID_WKUP_R5FSS0_0;
    require(Bootloader_isCorePresent(loader, dm), "missing device manager");
    info.cpuInfo[dm].clkHz = Bootloader_socCpuGetClkDefault(dm);
    require(Bootloader_loadSelfCpu(loader, &info.cpuInfo[dm]) == SystemP_SUCCESS, "load device manager");
    DebugP_log("Starting C75SS0 and MCU R5F; handing WKUP R5F to the device manager\r\n");
    require(Bootloader_runCpu(loader, &info.cpuInfo[CSL_CORE_ID_C75SS0_0]) == SystemP_SUCCESS, "start DSP");
    /* Finish transmitting before FreeRTOS takes over the same UART. */
    UART_flushTxFifo(gUartHandle[CONFIG_HEADER_UART]);
    Drivers_uartClose();
    if (Bootloader_runCpu(loader, &info.cpuInfo[CSL_CORE_ID_MCU_R5FSS0_0]) != SystemP_SUCCESS) {
        Drivers_uartOpen();
        require(0, "start MCU R5F");
    }

    Bootloader_close(loader);
    Board_driversClose();
    Drivers_close();
    Dpl_deinit();
    Bootloader_JumpSelfCpu();  /* Transfer WKUP R5 to TI's device manager. */
    return 0;
}
