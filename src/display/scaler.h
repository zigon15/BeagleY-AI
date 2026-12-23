#pragma once

#include "display.h"
#include <drivers/dss/v1/hw_include/V3/cslr_dss.h>

typedef struct {
    uint32_t center[9], side[16];
} DssFilter;
#include "filters.h"

/* The camera viewport is constrained to 1/2..1 of the input dimensions.
 * TI's M20 covers downscaling through 1.5:1; M28 covers through 2:1.
 * NV12 chroma is half size on both axes, so always uses M16 here. */
static inline const DssFilter *filterFor(unsigned src, unsigned dst)
{
    if (src <= dst) return &filterM16;
    return 2*src <= 3*dst ? &filterM20 : &filterM28;
}

static inline void setFilter(volatile uint32_t *center, volatile uint32_t *side,
                             const DssFilter *f)
{
    for (unsigned i = 0; i < 9; ++i) center[i] = f->center[i];
    for (unsigned i = 0; i < 16; ++i) side[i] = f->side[i];
}

/* Signed Q8 matrix in DSS input order Y, Cr, Cb. Offsets are signed
 * 13-bit values in sixteenths of a code value, starting at bits 3 and 19. */
static inline void videoColorInit(CSL_dss_vidRegs *v)
{
    v->CSC_COEF0 = 298 | (409<<16);
    v->CSC_COEF1 = 298<<16;
    v->CSC_COEF2 = (2048-208) | ((2048-100)<<16);
    v->CSC_COEF3 = 298;
    v->CSC_COEF4 = 516;
    v->CSC_COEF5 = ((8192U-256)<<3) | ((8192U-2048)<<19);
    v->CSC_COEF6 = (8192U-2048)<<3;
    v->CSC_COEF7 = 0;
    setFilter(v->FIR_COEF_H0_C,v->FIR_COEF_H12_C,&filterM16);
    setFilter(v->FIR_COEF_V0_C,v->FIR_COEF_V12_C,&filterM16);
}

static inline void videoSize(CSL_dss_vidRegs *v, unsigned w, unsigned h)
{
    v->PICTURE_SIZE = ((HEIGHT-1)<<16) | (WIDTH-1);
    setFilter(v->FIR_COEF_H0,v->FIR_COEF_H12,filterFor(WIDTH,w));
    setFilter(v->FIR_COEF_V0,v->FIR_COEF_V12,filterFor(HEIGHT,h));
    v->SIZE = ((h-1)<<16) | (w-1);
    v->FIRH = ((uint32_t)WIDTH<<21)/w;
    v->FIRV = ((uint32_t)HEIGHT<<21)/h;
    v->FIRH2 = ((uint32_t)WIDTH<<20)/w;
    v->FIRV2 = ((uint32_t)HEIGHT<<20)/h;
    /* Horizontal is always five taps. Select five vertically too, including
     * at native resolution where both chroma axes still need upsampling. */
    v->ATTRIBUTES = CSL_DSS_VID_ATTRIBUTES_ENABLE_MASK |
        CSL_DSS_VID_ATTRIBUTES_BUFPRELOAD_MASK |
        CSL_DSS_VID_ATTRIBUTES_COLORCONVENABLE_MASK | CSL_DSS_VID_ATTRIBUTES_FULLRANGE_MASK |
        CSL_DSS_VID_ATTRIBUTES_VERTICALTAPS_MASK | CSL_DSS_VID_ATTRIBUTES_RESIZEENABLE_MASK |
        (CSL_DSS_VID_ATTRIBUTES_FORMAT_VAL_YUV420_NV12 << CSL_DSS_VID_ATTRIBUTES_FORMAT_SHIFT);
}

static inline void scaleOpaqueRgb(CSL_dss_vidRegs *v)
{
    setFilter(v->FIR_COEF_H0,v->FIR_COEF_H12,&filterM16);
    setFilter(v->FIR_COEF_V0,v->FIR_COEF_V12,&filterM16);
    v->PICTURE_SIZE = ((HEIGHT/2-1)<<16) | (WIDTH/2-1);
    v->SIZE = ((HEIGHT-1)<<16) | (WIDTH-1);
    v->FIRH = v->FIRV = 1U << 20;
    v->ATTRIBUTES = CSL_DSS_VID_ATTRIBUTES_ENABLE_MASK |
        CSL_DSS_VID_ATTRIBUTES_BUFPRELOAD_MASK |
        CSL_DSS_VID_ATTRIBUTES_VERTICALTAPS_MASK | CSL_DSS_VID_ATTRIBUTES_RESIZEENABLE_MASK |
        (CSL_DSS_VID_ATTRIBUTES_FORMAT_VAL_XRGB32_8888 << CSL_DSS_VID_ATTRIBUTES_FORMAT_SHIFT);
}

static inline void videoReadback(const CSL_dss_vidRegs *v, VideoReport *r)
{
    r->attributes = v->ATTRIBUTES;
    r->base = v->BA_0;
    r->uv = v->BA_UV_0;
    r->size = v->SIZE;
    r->fir[0] = v->FIRH;
    r->fir[1] = v->FIRV;
    r->fir[2] = v->FIRH2;
    r->fir[3] = v->FIRV2;
    r->center[0] = v->FIR_COEF_H0_C[8];
    r->center[1] = v->FIR_COEF_V0_C[8];
    r->side[0] = v->FIR_COEF_H12_C[8];
    r->side[1] = v->FIR_COEF_V12_C[8];
    r->csc[0] = v->CSC_COEF0;
    r->csc[1] = v->CSC_COEF1;
    r->csc[2] = v->CSC_COEF2;
    r->csc[3] = v->CSC_COEF3;
    r->csc[4] = v->CSC_COEF4;
    r->csc[5] = v->CSC_COEF5;
    r->csc[6] = v->CSC_COEF6;
    r->csc[7] = v->CSC_COEF7;
}
