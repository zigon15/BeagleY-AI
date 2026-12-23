#include <string.h>
#include <drivers/bootloader.h>
#include <kernel/dpl/CacheP.h>
#include "ti_drivers_config.h"
#include "ti_board_open_close.h"
#include "console-uart.h"
#include "project_name.h"
#ifdef PLATFORM_DSS1
#include <drivers/hw_include/j722s/csl_soc_qos.h>
#endif
#ifdef PLATFORM_SAMPLE
#include "sample.h"
#else
#include "mailbox.h"
#endif

/* SDK linker script reserves APPIMAGE at the certificate's load address. */
static uint8_t image[16 * 1024 * 1024] __attribute__((aligned(128), section(".bss.filebuf")));
static Bootloader_BootImageInfo info;

#ifdef PLATFORM_DSS1
/* Match TI's J722S R5 boot setup for the four DSS1 VBUSM initiators.
 * Display fetches need their own ordering domain, independent of bulk
 * traffic. Keep the address-select bits and other masters untouched. */
static void displayReadOrder(void)
{
    volatile uint32_t *channels = (void *)(CSL_QOS_DSS1_VBUSM_DMA_MMR_BASE+0x100U);
    const uint32_t orderMask = 15U << 4;
    unsigned configured = 0;
    for (unsigned i = 0; i < CSL_QOS_DSS1_VBUSM_DMA_CHANNEL_COUNT; ++i) {
        channels[i] |= orderMask;
        __asm__ volatile ("dsb sy" ::: "memory");
        configured += (channels[i] & orderMask) == orderMask;
    }
    DebugP_log("-%s DSS1 OrderID 15: %u/%u channels\r\n",
               configured == CSL_QOS_DSS1_VBUSM_DMA_CHANNEL_COUNT ? "{I}" : "{W}",
               configured,CSL_QOS_DSS1_VBUSM_DMA_CHANNEL_COUNT);
}
#endif

static void require(bool ok, const char *stage)
{
    if (!ok) {
        DebugP_log("-{E} Boot failed: %s\r\n-COMPLETE\r\n\r\n", stage);
        UART_flushTxFifo(gUartHandle[CONFIG_CONSOLE_UART]);
        for (;;) {}
    }
}

int main(void)
{
    if (Bootloader_socWaitForFWBoot() != SystemP_SUCCESS ||
        Bootloader_socOpenFirewalls() != SystemP_SUCCESS)
        for (;;) {}
    System_init();
    configureConsoleUart();
    Drivers_uartOpen();
    DebugP_log("\r\n\r\n----- STARTUP " PROJECT_NAME " -----\r\n"
               "@INFO Loading FreeRTOS from SD:\r\n");
    require(DDR_isInitDone(), "DDR");
#ifdef PLATFORM_DSS1
    displayReadOrder();
#endif
    Drivers_mmcsdOpen();
    require(gMmcsdHandle[CONFIG_MMCSD0] != NULL, "MMC1");
    Drivers_udmaOpen();
    require(Board_driversOpen() == SystemP_SUCCESS, "board drivers");
    Drivers_ffOpen();
    require(gFFDisks[FF_PARTITION_SD0].pxIOManager &&
            FF_Mounted(gFFDisks[FF_PARTITION_SD0].pxIOManager), "mount SD");
    FF_FILE *file = ff_fopen("/sd0/app", "rb");
    require(file != NULL, "open /sd0/app");
    size_t bytes = ff_filelength(file);
    require(bytes && bytes <= sizeof(image), "image size");
    require(ff_fread(image, 1, bytes, file) == bytes, "read /sd0/app");
    ff_fclose(file);

    Bootloader_Params params;
    Bootloader_Params_init(&params);
    params.memArgsAppImageBaseAddr = (uintptr_t)image;
    Bootloader_Handle loader = Bootloader_open(CONFIG_BOOTLOADER_SD_SBL, &params);
    require(loader != NULL, "loader");
    ((Bootloader_Config *)loader)->scratchMemPtr = image;
    Bootloader_BootImageInfo_init(&info);
    require(Bootloader_parseMultiCoreAppImage(loader, &info) == SystemP_SUCCESS, "authenticate app");
    const unsigned dm = CSL_CORE_ID_WKUP_R5FSS0_0;
    require(!Bootloader_socIsMCUResetIsoEnabled(), "MCU reset isolation");
    require(Bootloader_isCorePresent(loader, dm), "WKUP");
#ifdef PLATFORM_DSP
    const unsigned dsp = CSL_CORE_ID_C75SS0_0;
    require(Bootloader_isCorePresent(loader,dsp), "C75");
    info.cpuInfo[dsp].clkHz = Bootloader_socCpuGetClkDefault(dsp);
#endif
#ifdef PLATFORM_MCU
    const unsigned mcu = CSL_CORE_ID_MCU_R5FSS0_0;
    require(Bootloader_isCorePresent(loader,mcu), "MCU");
    info.cpuInfo[mcu].clkHz = Bootloader_socCpuGetClkDefault(mcu);
    require(Bootloader_loadCpu(loader, &info.cpuInfo[mcu]) == SystemP_SUCCESS, "load MCU");
#endif
#ifdef PLATFORM_DSP
    require(Bootloader_loadCpu(loader, &info.cpuInfo[dsp]) == SystemP_SUCCESS, "load C75");
#endif
    info.cpuInfo[dm].clkHz = Bootloader_socCpuGetClkDefault(dm);
    require(Bootloader_loadSelfCpu(loader, &info.cpuInfo[dm]) == SystemP_SUCCESS, "load WKUP");
    memset(MAILBOX, 0, sizeof(*MAILBOX));
    MAILBOX->abi = PLATFORM_ABI;
    CacheP_wbInv(MAILBOX, sizeof(*MAILBOX), CacheP_TYPE_ALLD);
    __asm__ volatile ("dsb sy" ::: "memory");
#ifdef PLATFORM_DSP
    require(Bootloader_runCpu(loader, &info.cpuInfo[dsp]) == SystemP_SUCCESS, "release C75");
#endif
#ifdef PLATFORM_MCU
    require(Bootloader_runCpu(loader, &info.cpuInfo[mcu]) == SystemP_SUCCESS, "release MCU");
#endif
    Bootloader_close(loader);
    DebugP_log("-{I} Signed multicore application (%u bytes)\r\n"
               "-COMPLETE\r\n\r\n", (unsigned)bytes);
    UART_flushTxFifo(gUartHandle[CONFIG_CONSOLE_UART]);
    Board_driversClose();
    Drivers_close();
    (void)SOC_moduleClockEnable(TISCI_DEV_MMCSD1, 0);
    Dpl_deinit();
    Bootloader_JumpSelfCpu();
    return 0;
}
