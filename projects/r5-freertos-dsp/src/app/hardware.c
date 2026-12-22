#include "hardware.h"
#include "console-uart.h"
#include "mailbox.h"
#include "rtosprint.h"
#include <drivers/device_manager/sciclient.h>
#include <kernel/dpl/CacheP.h>
#include <kernel/dpl/MpuP_armv7.h>
#include <kernel/nortos/dpl/common/printf.h>
#include <string.h>

static const char *enabled(uint32_t value)
{
    return value ? "enabled" : "disabled";
}

static const char *moduleState(uint32_t id)
{
    uint32_t state, reset, losses;
    if (Sciclient_pmGetModuleState(id, &state, &reset, &losses, 100) != SystemP_SUCCESS)
        return "unknown";
    switch (state) {
    case TISCI_MSG_VALUE_DEVICE_HW_STATE_ON: return "ON";
    case TISCI_MSG_VALUE_DEVICE_HW_STATE_OFF: return "OFF";
    case TISCI_MSG_VALUE_DEVICE_HW_STATE_TRANS: return "transition";
    default: return "unknown";
    }
}

static void clockText(char *out, size_t size, uint32_t device, uint32_t clock)
{
    uint64_t hz;
    if (Sciclient_pmGetModuleClkFreq(device, clock, &hz, 100) == SystemP_SUCCESS && hz)
        snprintf(out, size, "%u Hz", (unsigned)hz);
    else
        snprintf(out, size, "unknown");
}

void reportHardware(uint32_t ticklessHz)
{
    /* Query after the result. A released software vote does not prove that
     * a device is off: another host can still have a reference. */
    char r5[24], dsp[24];
    clockText(r5, sizeof(r5), TISCI_DEV_WKUP_R5FSS0_CORE0, TISCI_DEV_WKUP_R5FSS0_CORE0_CPU_CLK);
    clockText(dsp, sizeof(dsp), TISCI_DEV_C7X256V0_C7XV_CORE_0, TISCI_DEV_C7X256V0_C7XV_CORE_0_C7XV_CLK);
    uint32_t caches = CacheP_getEnabled();
    const char *mcu = moduleState(TISCI_DEV_MCU_R5FSS0_CORE0);
    const char *sd = moduleState(TISCI_DEV_MMCSD1);
    const struct boot_timing b = *BOOT_TIMING;
    bool sampled = MAILBOX->dspClockChecked != 0;
    __asm__ volatile ("dmb sy" ::: "memory");
    uint32_t l1d = MAILBOX->dspL1d;
    rtosPrintf("@INFO Hardware configuration:\r\n"
               "-{I} WKUP R5F: %s | FreeRTOS + SCI Server | %s\r\n"
               "-{I} WKUP ICache: %s, 32 KiB | DCache: %s, 32 KiB | MPU: %s\r\n"
               "-{I} C75SS0: %s | %s\r\n"
               "-{I} C75 DCache: %s, 64 KiB (%s) | MMU: %s\r\n"
               "-{%c} MCU R5F: %s | MAIN R5F: %s\r\n"
               "-{I} C75SS1: %s | A53 cluster: %s | GPU: %s\r\n"
               "-{I} DDR: %u Hz | GTC: %u Hz\r\n"
               "-{%c} SD at boot: %s, %u MHz, %u-bit, DMA %s | MMC1 now: %s\r\n"
               "-{I} UART0: %u 8N1, no flow control, 1024-byte TX ring\r\n"
               "-COMPLETE\r\n\r\n",
               r5, ticklessHz ? "tickless WFI" : "clock check failed",
               enabled(caches & CacheP_TYPE_L1P), enabled(caches & CacheP_TYPE_L1D), enabled(MpuP_isEnable()),
               dsp, !sampled ? "clock check pending" :
                    MAILBOX->dspTicklessHz ? "tickless IDLE" : "clock check failed",
               MAILBOX->dspEntry ? enabled(l1d & 1U) : "unknown",
               l1d & 16U ? "write-back" : "write-through",
               MAILBOX->dspEntry ? enabled(MAILBOX->dspMmu) : "unknown",
               strcmp(mcu, "OFF") ? 'W' : 'I', mcu, moduleState(TISCI_DEV_R5FSS0_CORE0),
               moduleState(TISCI_DEV_C7X256V1_C7XV_CORE_0), moduleState(TISCI_DEV_A53SS0),
               moduleState(TISCI_DEV_GPU0), (unsigned)b.ddrHz, (unsigned)b.gtcHz,
               strcmp(sd, "OFF") ? 'W' : 'I',
               b.sdMHz == 200 ? "SDR104" : b.sdMHz == 100 ? "SDR50" : b.sdMHz == 50 ? "High Speed" : "Default",
               (unsigned)b.sdMHz, (unsigned)b.sdWidth, enabled(b.sdDma), sd,
               (unsigned)CONSOLE_UART_BAUD);
}
