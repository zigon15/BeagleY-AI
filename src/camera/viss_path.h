#pragma once

#include <drivers/udma.h>
#include <drivers/fvid2.h>
#include <drivers/vhwa/include/vhwa_m2mViss.h>
#include "denoise.h"

/* VISS calculates LSE output-line timing during SET_PARAMS, before the
 * separate RAWFE ioctl. For 2x2 DPC the SDK subtracts two lines from its
 * four-line DPC budget via cfa_mode. Preserve the SDK's original timing
 * when bypassing DPC, including when switching back from a filtered frame. */
static inline void vissPath(Vhwa_M2mVissParams *p, const CameraSettings *s)
{
    p->enableDpc = s->dpc != DPC_OFF;
    p->enableNsf4 = s->noise != NOISE_OFF;
    p->cfa_mode = p->enableDpc ? RFE_CFA_CFG_MODE_2_LEGACY : RFE_CFA_CFG_MODE_4;
}

/* Scale both the intercept and Q8 slope of every segment. Keep the
 * brightness breakpoints and the unused second table unchanged. */
static inline void vissDpc(const Vhwa_M2mVissParams *p, Rfe_DpcOtfConfig *dpc, unsigned level)
{
    static const unsigned x[] = {0,512,1024,2048,4096,8192,16384,32768};
    _Static_assert(RFE_DPC_OTF_LUT_SIZE == 8, "unexpected DPC table");
    unsigned scale = level == DPC_LOW ? 16 : level == DPC_MEDIUM ? 4 : 1;
    /* RGGB: red at (0,0), table 1 for all four sites. */
    *dpc = (Rfe_DpcOtfConfig){.enable=p->enableDpc,.cfa_mode=p->cfa_mode};
    for (unsigned i = 0; i < RFE_DPC_OTF_LUT_SIZE; ++i) {
        dpc->thrx[i] = dpc->lut2_thrx[i] = x[i];
        dpc->threshold[i] = dpcThreshold[i]*scale;
        dpc->slope[i] = dpcSlope[i]*scale;
        dpc->lut2_threshold[i] = 65535;
    }
}
