#include "dss_clock.h"
#include <drivers/soc.h>
#include <drivers/sciclient.h>
#include <string.h>

/* The MCU's polled Sciclient counts iterations, not RTOS ticks. */
enum { WAIT = 1000000, DSS = TISCI_DEV_DSS1, DPI = TISCI_DEV_DSS1_DPI_0_IN_CLK };

static bool record(ClockReport *r, const char *op, unsigned dev, unsigned clk,
                   uint32_t value, int32_t status, bool valid)
{
    if (r->count == MAX_CLOCK_STEPS)
        return false;
    ClockStep *s = &r->step[r->count++];
    strncpy(s->operation, op, sizeof(s->operation)-1);
    s->device = dev;
    s->clock = clk;
    s->value = value;
    s->status = status;
    s->valid = valid && status == SystemP_SUCCESS;
    return s->valid;
}

static bool route(ClockReport *r, const char *name, unsigned dev, unsigned parent)
{
    uint32_t actual = 0;
    int32_t rc = Sciclient_pmSetModuleClkParent(dev, 0, parent, WAIT);
    bool set = record(r, name, dev, 0, parent, rc, true);
    rc = Sciclient_pmGetModuleClkParent(dev, 0, &actual, WAIT);
    return record(r, "Parent readback", dev, 0, actual, rc, actual == parent) && set;
}

static bool routeOutput(ClockReport *r, const CSL_main_ctrl_mmr_cfg0Regs *ctrl)
{
    /* J722S Device Manager unlocks MAIN partitions 2 and 6. DPI0_OUT_SEL
     * (offset 0x4128) is in partition 1. KICK0 bit 0 reads 1 if unlocked. */
    const unsigned dev = TISCI_DEV_DPI0_OUT_SEL_DEV_VD;
    const unsigned parent = TISCI_DEV_DPI0_OUT_SEL_DEV_VD_CLK_PARENT_K3_DSS_UL_MAIN_1_DPI_0_OUT_CLK;
    const uint32_t mask = CSL_MAIN_CTRL_MMR_CFG0_DPI0_OUT_SEL_OUTSEL_MASK;
    const uint32_t initial = ctrl->LOCK1_KICK0 & 1U;
    record(r, "MAIN1 unlocked before", dev, NO_CLOCK, initial, 0, true);
    record(r, "DPI0_OUT_SEL before", dev, NO_CLOCK, ctrl->DPI0_OUT_SEL & mask, 0, true);

    if (!initial)
        SOC_controlModuleUnlockMMR(SOC_DOMAIN_ID_MAIN, 1);
    uint32_t unlocked = ctrl->LOCK1_KICK0 & 1U;
    bool ok = record(r, "MAIN1 unlocked for mux", dev, NO_CLOCK, unlocked, 0, unlocked == 1);
    if (ok)
        ok = route(r, "VOUT0 select DSS1 DPI0", dev, parent);

    /* Restore the original protection even if the SCI transaction failed. */
    if (!initial)
        SOC_controlModuleLockMMR(SOC_DOMAIN_ID_MAIN, 1);
    uint32_t restored = ctrl->LOCK1_KICK0 & 1U;
    ok &= record(r, "MAIN1 unlocked after", dev, NO_CLOCK, restored, 0, restored == initial);
    uint32_t selected = ctrl->DPI0_OUT_SEL & mask;
    ok &= record(r, "DPI0_OUT_SEL readback", dev, NO_CLOCK, selected, 0, selected == 2U);
    return ok;
}

static bool configure(ClockReport *r, const CSL_main_ctrl_mmr_cfg0Regs *ctrl)
{
    /* Isolate the other port on PLL18 before retuning PLL17 for VP0. */
    if (!route(r, "DPI1 select PLL18", TISCI_DEV_DSS1_DPI1_PLLSEL_DEV_VD,
               TISCI_DEV_DSS1_DPI1_PLLSEL_DEV_VD_CLK_PARENT_HSDIV0_16FFT_MAIN_18_HSDIVOUT0_CLK) ||
        !route(r, "DPI0 select PLL17", TISCI_DEV_DSS1_DPI0_PLLSEL_DEV_VD,
               TISCI_DEV_DSS1_DPI0_PLLSEL_DEV_VD_CLK_PARENT_HSDIV0_16FFT_MAIN_17_HSDIVOUT0_CLK) ||
        !routeOutput(r, ctrl))
        return false;

    int32_t rc = Sciclient_pmSetModuleState(DSS, TISCI_MSG_VALUE_DEVICE_SW_STATE_ON,
        TISCI_MSG_FLAG_AOP | TISCI_MSG_FLAG_DEVICE_RESET_ISO, WAIT);
    if (!record(r, "Power on", DSS, NO_CLOCK, TISCI_MSG_VALUE_DEVICE_SW_STATE_ON, rc, true))
        return false;
    rc = Sciclient_pmSetModuleRst(DSS, 0, WAIT);
    if (!record(r, "Release reset", DSS, NO_CLOCK, 0, rc, true))
        return false;

    rc = Sciclient_pmModuleClkRequest(DSS, DPI, TISCI_MSG_VALUE_CLOCK_SW_STATE_UNREQ,
                                      TISCI_MSG_FLAG_CLOCK_ALLOW_FREQ_CHANGE, WAIT);
    bool ok = record(r, "Gate DPI0", DSS, DPI, TISCI_MSG_VALUE_CLOCK_SW_STATE_UNREQ, rc, true);
    if (ok)
        ok = route(r, "DPI0 internal clock", DSS,
                   TISCI_DEV_DSS1_DPI_0_IN_CLK_PARENT_MAIN_DSS1_DPI0__PLLSEL_OUT0);
    if (ok) {
        /* The RM/PM HAL forwards a DSS1 input request (232:0) to the
         * selected parent, including its checks for other PLL users. */
        uint64_t possible = 0;
        rc = Sciclient_pmQueryModuleClkFreq(DSS, DPI, PIXEL_HZ, &possible, WAIT);
        record(r, "Query DPI0 Hz", DSS, DPI, possible, rc, possible == PIXEL_HZ);
        rc = Sciclient_pmSetModuleClkFreq(DSS, DPI, PIXEL_HZ,
                                         TISCI_MSG_FLAG_CLOCK_ALLOW_FREQ_CHANGE, WAIT);
        ok = record(r, "Set DPI0 Hz", DSS, DPI, PIXEL_HZ, rc, true);
    }
    /* Restore the gate even on error so the diagnostic readback and a
     * subsequent attempt both see the actual running clock. */
    rc = Sciclient_pmModuleClkRequest(DSS, DPI, TISCI_MSG_VALUE_CLOCK_SW_STATE_REQ, 0, WAIT);
    return record(r, "Enable DPI0", DSS, DPI, TISCI_MSG_VALUE_CLOCK_SW_STATE_REQ, rc, true) && ok;
}

bool pixelClock(ClockReport *r, const CSL_main_ctrl_mmr_cfg0Regs *ctrl)
{
    memset(r, 0, sizeof(*r));
    bool ok = configure(r, ctrl);
    /* Always collect independent SCI diagnostics. Do not access the DSS
     * registers until the module and both clocks are confirmed active. */
    uint32_t power = 0, resets = 0, losses = 0, ready = 0;
    int32_t rc = Sciclient_pmGetModuleState(DSS, &power, &resets, &losses, WAIT);
    ok &= record(r, "Hardware state", DSS, NO_CLOCK, power, rc,
                 power == TISCI_MSG_VALUE_DEVICE_HW_STATE_ON);
    ok &= record(r, "Reset mask", DSS, NO_CLOCK, resets, rc, resets == 0);
    uint64_t hz = 0;
    rc = Sciclient_pmGetModuleClkFreq(DSS, TISCI_DEV_DSS1_DSS_FUNC_CLK, &hz, WAIT);
    ok &= record(r, "Functional Hz", DSS, TISCI_DEV_DSS1_DSS_FUNC_CLK, hz, rc, hz != 0);
    rc = Sciclient_pmModuleGetClkStatus(DSS, DPI, &ready, WAIT);
    ok &= record(r, "DPI0 ready", DSS, DPI, ready, rc, ready == TISCI_MSG_VALUE_CLOCK_HW_STATE_READY);
    hz = 0;
    rc = Sciclient_pmGetModuleClkFreq(DSS, DPI, &hz, WAIT);
    r->pixelRead = rc == SystemP_SUCCESS;
    r->pixelHz = hz;
    ok &= record(r, "DPI0 readback Hz", DSS, DPI, hz, rc, hz == PIXEL_HZ);
    return ok;
}
