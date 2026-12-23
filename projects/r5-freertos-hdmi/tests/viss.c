#include <assert.h>
#include <stdio.h>
#include "camera.h"
#include "viss_path.h"

/* Exercise the firmware's control path with local register readbacks. */
static struct { CameraReport camera; } mailbox;
static uint32_t registers[0x30000/4];
#undef CSL_VPAC0_IVPAC_TOP_0_CFG_SLV_PAR_VPAC_VISS0_S_VBUSP_MMR_CFG_VISS_TOP_BASE
#define CSL_VPAC0_IVPAC_TOP_0_CFG_SLV_PAR_VPAC_VISS0_S_VBUSP_MMR_CFG_VISS_TOP_BASE ((uintptr_t)registers)
#include "isp.c"

static unsigned creates, closes, callbacks, formats, rawWrites, noiseWrites;
static bool failH3a, failCallback, failClose;
static uint32_t rawGains[4], noiseGains[4];

int32_t UdmaInitPrms_init(uint32_t id, Udma_InitPrms *p)
{
    assert(!creates && id == UDMA_INST_ID_BCDMA_0);
    *p = (Udma_InitPrms){0};
    return 0;
}

int32_t Udma_init(Udma_DrvHandle driver, const Udma_InitPrms *p)
{
    assert(!creates && driver == &dma && p->enableUtc);
    return 0;
}

void Viss_getIrqInfo(Vhwa_IrqInfo *info) { *info = (Vhwa_IrqInfo){0}; }

int32_t Vhwa_m2mVissInit(Vhwa_M2mVissInitParams *p)
{
    assert(!creates && p->udmaDrvHndl == &dma);
    assert(p->irqInfo.irqNum == CSLR_MCU_R5FSS0_CORE0_CPU0_INTR_VPAC0_VPAC_LEVEL_0);
    return 0;
}

int32_t Vhwa_m2mVissAllocSl2(const Vhwa_M2mVissSl2Params *p)
{
    assert(!creates && p->inCcsf == FVID2_CCSF_BITS10_UNPACKED16);
    return 0;
}

int32_t SemaphoreP_constructBinary(SemaphoreP_Object *sem, uint32_t value)
{
    assert(!creates && sem == &complete && !value);
    return 0;
}

void SemaphoreP_post(SemaphoreP_Object *sem) { assert(sem == &complete); }
void CacheP_wbInv(void *p, uint32_t size, uint32_t type)
{
    assert(p == statistics && size == sizeof(statistics) && type == CacheP_TYPE_ALLD);
}

Fvid2_Handle Fvid2_create(uint32_t id, uint32_t instance, void *args, void *status,
                          const Fvid2_CbParams *cb)
{
    assert(id == FVID2_VHWA_M2M_VISS_DRV_ID && instance == VHWA_M2M_VISS_DRV_INST0);
    assert(creates == closes && args && !status && cb->cbFxn == finished);
    ++creates;
    return &creates; /* The SDK can reuse the same address after close. */
}

int32_t Fvid2_delete(Fvid2_Handle h, void *args)
{
    assert(h == &creates && creates == closes+1 && !args);
    ++closes;
    return failClose ? FVID2_EFAIL : 0;
}

int32_t Fvid2_control(Fvid2_Handle h, uint32_t cmd, void *arg, void *status)
{
    assert(h == &creates && creates == closes+1 && !status);
    if (cmd == IOCTL_VHWA_M2M_VISS_SET_PARAMS) {
        Vhwa_M2mVissParams *p = arg;
        assert(callbacks < creates && p->inFmt.width == WIDTH && p->inFmt.height == HEIGHT);
        ++formats;
    } else if (cmd == IOCTL_VHWA_M2M_VISS_REGISTER_ERR_CB) {
        Viss_ErrEventParams *e = arg;
        assert(e->cbFxn == fault && e->appData == &mailbox.camera);
        if (failCallback) return FVID2_EFAIL;
        ++callbacks;
    } else if (cmd == IOCTL_RFE_SET_CONFIG) {
        Rfe_Control *c = arg;
        if (c->module == RFE_MODULE_GAIN_OFST) {
            memcpy(rawGains,c->wbConfig->gain,sizeof(rawGains));
            ++rawWrites;
        } else if (c->module == RFE_MODULE_DPC_OTF) {
            assert(c->dpcOtfCfg->enable == params.enableDpc);
            CSL_rawfe_cfgRegs *regs = (void *)&registers[CSL_VPAC_VISS_RAWFE_CFG_REGS_BASE/4];
            regs->OTFDPC_EN = c->dpcOtfCfg->enable;
        }
    } else if (cmd == IOCTL_NSF4_SET_CONFIG) {
        Nsf4v_Config *cfg = arg;
        assert(params.enableNsf4);
        memcpy(noiseGains,cfg->gains,sizeof(noiseGains));
        ++noiseWrites;
    } else if (cmd == IOCTL_H3A_SET_CONFIG) {
        if (failH3a) return FVID2_EFAIL;
        ((H3a_Config *)arg)->outputSize = H3A_BYTES;
    } else assert(cmd == IOCTL_FCP_SET_CONFIG);
    return 0;
}

static void checkGains(const uint32_t *g, unsigned red, unsigned green, unsigned blue)
{
    assert(g[0] == red && g[1] == green && g[2] == green && g[3] == blue);
}

static void transitions(void)
{
    CameraReport *r = &mailbox.camera;
    CameraSettings s = cameraDefaults(false);
    s.dpc = true;
    s.red = 886;
    s.blue = 788;
    assert(!ispOpen(r,&s) && creates == 1 && r->dpcActive);
    checkGains(rawGains,886,512,788);
    assert(!noiseWrites);

    s.noise = NOISE_LOW;
    assert(!ispAdjust(&s) && creates == 2 && r->dpcActive && r->noiseLevel == NOISE_LOW);
    checkGains(rawGains,512,512,512);
    checkGains(noiseGains,886,512,788);
    s.red = 812;
    s.green = 480;
    assert(!ispAdjust(&s) && rawWrites == 2 && noiseWrites == 2);
    checkGains(noiseGains,812,480,788);
    s.noise = NOISE_AUTO;
    s.gain = 10*GAIN_ONE;
    assert(!ispAdjust(&s) && r->noiseLevel == NOISE_HIGH);
    assert(!ispAdjust(&s) && creates == 2 && formats == 2 && noiseWrites == 3);

    s.dpc = false;
    assert(!ispAdjust(&s) && creates == 3 && !r->dpcActive && noiseWrites == 4);
    s.noise = NOISE_OFF;
    assert(!ispAdjust(&s) && creates == 4 && !r->noiseLevel && noiseWrites == 4);
    checkGains(rawGains,812,480,788);

    /* Change noise while stopped, then restart again with the same path. */
    s.noise = NOISE_LOW;
    assert(!ispOpen(r,&s) && creates == 5);
    assert(!ispOpen(r,&s) && creates == 5 && callbacks == creates && formats == creates);
    checkGains(rawGains,512,512,512);
    checkGains(noiseGains,812,480,788);

    s.h3a = failH3a = true;
    assert(!ispOpen(r,&s) && !useH3a && r->meterErrors == 1 && creates == 6);
    failH3a = false;
    s.noise = NOISE_OFF;
    assert(!ispAdjust(&s) && !useH3a && creates == 7);
    assert(!ispOpen(r,&s) && useH3a && creates == 8 && callbacks == creates);
    s.dpc = true;
    failCallback = true;
    assert(ispAdjust(&s) == FVID2_EFAIL && r->stage == VISS_CALLBACK && !configured);
    failCallback = false;
    assert(!ispOpen(r,&s) && creates == 10 && r->dpcActive && useH3a);
    failClose = true;
    s.dpc = false;
    assert(ispAdjust(&s) == FVID2_EFAIL && r->stage == VISS_CLOSE);
    assert(!handle && !configured && creates == closes);
}

/* Exercise the same SDK initialization and format transitions as the MCU.
 * The SDK's default 4x4 timing must never survive a 2x2 DPC request. */
int main(void)
{
    Vhwa_M2mVissParams p = {0};
    Vhwa_m2mVissParamsInit(&p);
    const unsigned bypass = p.cfa_mode;
    Rfe_DpcOtfConfig dpc;
    CameraSettings s = cameraDefaults(false);
    vissPath(&p,&dpc,&s);
    assert(!p.enableDpc && !dpc.enable && !p.enableNsf4 && p.cfa_mode == bypass);
    assert(cameraSetting(&s,SET_DPC,1));
    vissPath(&p,&dpc,&s);
    assert(p.enableDpc && !p.enableNsf4 && dpc.enable);
    assert(p.cfa_mode == RFE_CFA_CFG_MODE_2_LEGACY && p.cfa_mode == dpc.cfa_mode);
    assert(dpc.cfa_phase == 0 && dpc.threshold[0] == 25 && dpc.thrx[7] == 32768);
    assert(cameraSetting(&s,SET_NOISE,NOISE_AUTO));
    vissPath(&p,&dpc,&s);
    assert(p.enableNsf4 && dpc.enable && p.cfa_mode == dpc.cfa_mode);
    assert(cameraSetting(&s,SET_DPC,0));
    vissPath(&p,&dpc,&s);
    assert(!p.enableDpc && !dpc.enable && p.cfa_mode == bypass && p.enableNsf4);
    s = cameraDefaults(true);
    vissPath(&p,&dpc,&s);
    assert(!p.enableNsf4 && !p.enableDpc && !dpc.enable && p.cfa_mode == bypass);
    transitions();
    puts("@INFO VISS Bayer timing, handle replacement, metering fallback and WB routing passed\r");
}
