#include <string.h>
#include "ti_drivers_config.h"
#include "ti_drivers_open_close.h"
#include "ti_board_open_close.h"
#include <drivers/bootloader.h>
#include <kernel/dpl/CacheP.h>
#include <kernel/dpl/ClockP.h>
#include "console.h"
#include "console-uart.h"
#include "gtc_time.h"
#include "mailbox.h"
#include "sd_boot.h"
#include "app_cert.h"

/* Use the same MCU SRAM bank as the Boot Manager (no MCU core required).
 * Larger images and cards without a usable ROM handoff load into DDR. */
#define PREFETCH ((uint8_t *)CSL_MCU_MSRAM_256K1_RAM_BASE)
static uint8_t image[4 * 1024 * 1024] __attribute__((aligned(128), section(".bss.filebuf")));
static struct boot_timing timing;  /* SRAM until DDR is ready */
static DDR_Params *pendingDDR;
static Bootloader_Handle loader;
static Bootloader_BootImageInfo info;
static bool switching, reading;
/* The J722S SDK exports these two stages of Bootloader_socCpuPowerOnReset. */
int32_t Bootloader_socCpuPowerOnResetC7x(uint32_t cpuId, uintptr_t entry, uint32_t initRam);
void Bootloader_socInitC7xL2Sram(uint32_t cpuId);

void Sbl_authDone(void)
{
    timing.authenticated = gtcCount();
}

static void halt(void)
{
    Sbl_sdRestore();
    consoleFlush();
    for (;;) {}
}

static void require(int success, const char *stage)
{
    if (!success) {
        DebugP_log("-{E} RTOS boot failed: %s\r\n-COMPLETE\r\n\r\n", stage);
        halt();
    }
}

/* Keep UART, UDMA and card state in WKUP SRAM. Start training after
 * either the ROM card's CMD6 query or the full driver's first ACMD41. */
int32_t Sbl_initDDR(DDR_Params *params)
{
    timing.uartStartUs = ClockP_getTimeUsec();
    configureConsoleUart();
    Drivers_uartOpen();
    if (!gUartHandle[CONFIG_CONSOLE_UART])
        for (;;) {}
    consoleInit();
    timing.uartReadyUs = ClockP_getTimeUsec();
    DebugP_log("\r\n\r\n----- STARTUP r5-freertos-dsp -----\r\n"
               "@INFO Loading BeagleY-AI RTOS firmware from SD:\r\n"
               "-{I} LPDDR4: %u Hz, %u handshakes\r\n", (uint32_t)params->clk1Freq, params->fshcount);
    pendingDDR = params;
    return SystemP_SUCCESS;
}

static bool parseImage(uint8_t *buffer)
{
    Bootloader_Params params;
    Bootloader_Params_init(&params);
    params.memArgsAppImageBaseAddr = (uintptr_t)buffer;
    loader = Bootloader_open(CONFIG_BOOTLOADER_SD_SBL, &params);
    require(loader != NULL, "bootloader open");
    ((Bootloader_Config *)loader)->scratchMemPtr = buffer;
    Bootloader_BootImageInfo_init(&info);
    timing.parseStart = gtcCount();
    int32_t status = Bootloader_parseMultiCoreAppImage(loader, &info);
    timing.parsed = gtcCount();
    if (status != SystemP_SUCCESS) {
        Bootloader_close(loader);
        loader = NULL;
        return false;
    }
    return true;
}

/* The PHY runs autonomously between PLL handshakes. Never touch DDR or
 * release a core here. The SDK still performs every frequency change. */
void Sbl_trainingWindow(unsigned completed)
{
    if (completed == 0) {
        uint64_t start = ClockP_getTimeUsec();
        if (switching)
            switching = Sbl_sdSwitchRom();
        while (ClockP_getTimeUsec() - start < 500U) {}
    } else if (completed == 1 && switching) {
        switching = false;
        reading = Sbl_sdPrefetch(PREFETCH, CSL_MCU_MSRAM_256K1_RAM_SIZE, &timing.imageBytes);
        if (reading) {
            timing.readStart = gtcCount();
            Sbl_prepareDsp();
        }
    } else if (completed == 3 && reading) {
        reading = false;
        if (!Sbl_sdFinish())
            return;
        timing.readEnd = gtcCount();
        CacheP_inv(PREFETCH, (timing.imageBytes + 511U) & ~511U, CacheP_TYPE_ALLD);
        /* Earlier cards used an absolute DDR destination. Only give TIFS
         * this build's move-to-certificate-start image before DDR is up.
         * Matching the certificate never replaces payload authentication. */
        if (timing.imageBytes == SIGNED_APP_BYTES && !memcmp(PREFETCH, appCert, sizeof(appCert)) &&
            parseImage(PREFETCH)) {
            timing.romRead = 1;
            timing.sdMHz = 50;
            timing.sdWidth = 4;
            timing.sdDma = 1;
        }
    }
}

void Sbl_trainDDR(void)
{
    DDR_Params *params = pendingDDR;
    if (!params)
        return;
    pendingDDR = NULL;
    timing.ddrStart = gtcCount();
    require(DDR_init(params) == SystemP_SUCCESS && DDR_isInitDone(), "DDR init");
    timing.ddrDone = gtcCount();
    uint64_t rate;
    if (Sciclient_pmGetModuleClkFreq(TISCI_DEV_DDR32SS0, TISCI_DEV_DDR32SS0_DDRSS_DDR_PLL_CLK,
                                    &rate, SystemP_WAIT_FOREVER) == SystemP_SUCCESS) {
        timing.ddrHz = (uint32_t)rate;
        DebugP_log("-{I} DDR clock readback: %u Hz\r\n", (uint32_t)rate);
    } else
        DebugP_log("-{W} DDR clock readback unavailable\r\n");
    /* Exercise external memory rather than just reading back the R5 cache. */
    volatile uint8_t *probe = image;
    for (unsigned i = 0; i < 512; ++i)
        probe[i] = (uint8_t)(i ^ (i >> 8) ^ 0xa5U);
    CacheP_wbInv(image, 512, CacheP_TYPE_ALLD);
    for (unsigned i = 0; i < 512; ++i)
        require(probe[i] == (uint8_t)(i ^ (i >> 8) ^ 0xa5U), "DDR readback");
    DebugP_log("-{I} DDR: OK\r\n");
    timing.ddrCheck = gtcCount();
}

/* Drivers_udmaOpen() is empty on this SDK. The work runs in System_init. */
int32_t Sbl_initUdma(Udma_DrvHandle handle, const Udma_InitPrms *params)
{
    timing.dmaStartUs = ClockP_getTimeUsec();
    int32_t status = Udma_init(handle, params);
    timing.dmaReadyUs = ClockP_getTimeUsec();
    return status;
}

/* Prepare the DSP in reset during DDR training or CMD11 settling.
 * No code is copied or run until authentication. */
void Sbl_prepareDsp(void)
{
    if (timing.ramReady)
        return;
    uint32_t dsp = CSL_CORE_ID_C75SS0_0;
    timing.prepareStart = gtcCount();
    require(Bootloader_socCpuRequest(dsp) == SystemP_SUCCESS, "request C75");
    timing.requested = gtcCount();
    require(Bootloader_socCpuSetClock(dsp, Bootloader_socCpuGetClkDefault(dsp)) == SystemP_SUCCESS, "C75 clock");
    timing.clocked = gtcCount();
    require(Bootloader_socCpuPowerOnResetC7x(dsp, 0, 0) == SystemP_SUCCESS, "C75 power/reset");
    timing.powered = gtcCount();
    Bootloader_socInitC7xL2Sram(dsp);
    timing.ramReady = gtcCount();
}

static void closeCard(void)
{
    Drivers_mmcsdClose();
    if (Sbl_sdPowerDown()) {
        Sbl_sdRestore();
        ClockP_usleep(5000);
    }
}

static bool openCard(unsigned ceiling)
{
    /* Compare the MBR at both speeds before trusting FAT or the app. The
     * aligned image buffer is still scratch space here. CMD6 uses PIO. */
    Sbl_sdBegin(ceiling);
    MMCSD_Config *card = MMCSD_open(CONFIG_MMCSD0, &gMmcsdParams[CONFIG_MMCSD0]);
    gMmcsdHandle[CONFIG_MMCSD0] = card;
    if (!card)
        return false;
    require(!pendingDDR && DDR_isInitDone(), "DDR during MMC1 open");
    if (!timing.sdReady)
        timing.sdOpen = gtcCount();
    timing.sdTap = 0;
    require(MMCSD_getBlockSize(card) == 512, "MMC1 sector size");
    if (MMCSD_read(card, image, 0, 1) != SystemP_SUCCESS)
        return false;
    CacheP_inv(image, 512, CacheP_TYPE_ALLD);
    if (image[510] != 0x55 || image[511] != 0xaa)
        return false;
    timing.sdMHz = Sbl_sdSelect(card, &timing.sdTap);
    if (!timing.sdMHz)
        return false;
    if (timing.sdMHz == 25)
        return true;
    memset(image + 512, 0, 512);
    if (MMCSD_read(card, image + 512, 0, 1) != SystemP_SUCCESS)
        return false;
    CacheP_inv(image + 512, 512, CacheP_TYPE_ALLD);
    return !memcmp(image, image + 512, 512);
}

static bool readApp(void)
{
    Drivers_ffOpen();
    if (!gFFDisks[FF_PARTITION_SD0].pxIOManager ||
        !FF_Mounted(gFFDisks[FF_PARTITION_SD0].pxIOManager))
        return false;
    timing.mounted = gtcCount();
    FF_FILE *file = ff_fopen("/sd0/app", "rb");
    if (!file)
        return false;
    size_t size = ff_filelength(file);
    require(size > 0 && size <= sizeof(image), "app size");
    timing.imageBytes = size;
    timing.fileOpen = gtcCount();
    /* Let even the last long line drain concurrently with the SD transfer. */
    MMCSD_Config *card = gMmcsdHandle[CONFIG_MMCSD0];
    const CSL_mmc_ctlcfgRegs *regs = (const CSL_mmc_ctlcfgRegs *)card->attrs->ctrlBaseAddr;
    timing.sdWidth = CSL_REG8_FEXT(&regs->HOST_CONTROL1, MMC_CTLCFG_HOST_CONTROL1_DATA_WIDTH) ? 4 : 1;
    timing.sdDma = card->object->enableDma;
    DebugP_log("-{I} Loading /sd0/app (%u bytes) at %u MHz\r\n"
               "-{I} Targets: C75SS0 and WKUP R5F application + device manager\r\n",
               (unsigned)size, (unsigned)timing.sdMHz);
    timing.readStart = gtcCount();
    size_t bytes = ff_fread(image, 1, size, file);
    timing.readEnd = gtcCount();
    ff_fclose(file);
    return bytes == size;
}

static void loadFromFat(void)
{
    unsigned ceiling = SD_MAX_MHZ;
    while (!openCard(ceiling)) {
        closeCard();
        require(ceiling > 25, "MMC1 open and verification");
        DebugP_log("-{W} MMC1 setup failed; retrying at up to %u MHz\r\n", ceiling / 2);
        ceiling /= 2;
    }
    timing.sdReady = gtcCount();
    Drivers_udmaOpen();
    require(Board_driversOpen() == SystemP_SUCCESS, "board drivers");
    timing.dmaOpen = gtcCount();
    timing.mountStart = timing.dmaOpen;
    while (!readApp()) {
        require(timing.sdMHz > 25, "mount or read /sd0/app");
        ceiling = timing.sdMHz > 50 ? 50 : 25;
        DebugP_log("-{W} SD read failed, retrying at up to %u MHz\r\n", ceiling);
        Drivers_ffClose();
        closeCard();
        if (!openCard(ceiling)) {
            closeCard();
            require(ceiling != 25 && openCard(25), "SD fallback");
        }
        timing.mountStart = gtcCount();
    }
    Sbl_sdPowerDown();
    require(parseImage(image), "parse app");
}

int main(void)
{
    if (Bootloader_socWaitForFWBoot() != SystemP_SUCCESS ||
        Bootloader_socOpenFirewalls() != SystemP_SUCCESS)
        for (;;) {}
    System_init();
    /* Pair WKUP_TIMER0 with the newly enabled GTC. Their epochs differ. */
    timing.gtcHz = gtcFrequency();
    timing.initUs = ClockP_getTimeUsec();
    timing.initCount = gtcCount();
    if (SD_ROM_HANDOFF && SIGNED_APP_BYTES <= CSL_MCU_MSRAM_256K1_RAM_SIZE &&
        pendingDDR && pendingDDR->fshcount == 3 && Sbl_sdProbeRom()) {
        switching = true;
        timing.sdOpen = gtcCount();
        Sbl_trainDDR();
        if (!timing.romRead) {
            DebugP_log("-{I} ROM SD handoff unavailable; using full card initialization\r\n");
            Sbl_sdAbortRom();
        }
    }
    if (!timing.romRead)
        loadFromFat();

    /* Never request, clock or release the MCU R5F. Drop any inherited device
     * vote without shutting down the MCU domain used for warm resets. */
    require(!Bootloader_isCorePresent(loader, CSL_CORE_ID_MCU_R5FSS0_0), "unexpected MCU image");
    if (Sciclient_pmSetModuleState(TISCI_DEV_MCU_R5FSS0_CORE0, TISCI_MSG_VALUE_DEVICE_SW_STATE_AUTO_OFF,
                                   TISCI_MSG_FLAG_AOP, SystemP_WAIT_FOREVER) != SystemP_SUCCESS)
        DebugP_log("-{W} Could not release MCU R5F power vote\r\n");
    uint32_t dsp = CSL_CORE_ID_C75SS0_0;
    require(Bootloader_isCorePresent(loader, dsp), "missing DSP");
    uint32_t dm = CSL_CORE_ID_WKUP_R5FSS0_0;
    require(Bootloader_isCorePresent(loader, dm), "missing device manager");
    Sbl_prepareDsp();
    info.cpuInfo[dsp].clkHz = Bootloader_socCpuGetClkDefault(dsp);
    timing.copyStart = gtcCount();
    require(Bootloader_rprcImageLoad(loader, &info.cpuInfo[dsp]) == SystemP_SUCCESS, "load DSP");
    timing.dspLoaded = gtcCount();
    memset((void *)MAILBOX_ADDRESS, 0, sizeof(struct mailbox));
    timing.launchCount = gtcCount();
    CacheP_wbInv((void *)MAILBOX_ADDRESS, sizeof(struct mailbox), CacheP_TYPE_ALLD);
    __asm__ volatile ("dsb sy" ::: "memory");
    timing.cacheDone = gtcCount();
    require(Bootloader_runCpu(loader, &info.cpuInfo[dsp]) == SystemP_SUCCESS, "start DSP");
    timing.dspReleased = gtcCount();
    Sbl_sdRestore();
    timing.sdRestored = gtcCount();
    /* C75 now boots concurrently with the load of the disjoint WKUP image. */
    info.cpuInfo[dm].clkHz = Bootloader_socCpuGetClkDefault(dm);
    require(Bootloader_loadSelfCpu(loader, &info.cpuInfo[dm]) == SystemP_SUCCESS, "load device manager");
    timing.dmLoaded = gtcCount();
    /* Finish transmitting before FreeRTOS takes over the same UART. */
    DebugP_log("-COMPLETE\r\n\r\n");
    timing.flushStart = gtcCount();
    consoleFlush();
    timing.flushed = gtcCount();
    timing.blockedUs = consoleBlockedUs();
    Drivers_uartClose();
    Bootloader_close(loader);
    if (!timing.romRead) {
        Board_driversClose();
        Drivers_close();
    }
    /* The running firmware needs DDR but no longer needs MMC1. */
    (void)SOC_moduleClockEnable(TISCI_DEV_MMCSD1, 0);
    timing.handoff = gtcCount();
    *BOOT_TIMING = timing;
    CacheP_wbInv((void *)BOOT_TIMING, sizeof(timing), CacheP_TYPE_ALLD);
    __asm__ volatile ("dsb sy" ::: "memory");
    Dpl_deinit();
    Bootloader_JumpSelfCpu();  /* Same R5, now running SCI Server and the application. */
    return 0;
}
