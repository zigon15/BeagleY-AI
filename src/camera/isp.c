#include "camera.h"
#include "viss_path.h"
#include <drivers/hw_include/j722s/cslr_intr_mcu_r5fss0_core0.h>
#include <drivers/hw_include/vpac/v4/cslr_vpac_viss.h>
#include <drivers/hw_include/vpac/v4/cslr_flexcc.h>
#include <drivers/hw_include/vpac/v4/cslr_rawfe.h>
#include <drivers/hw_include/vpac/v4/cslr_viss.h>
#include <drivers/hw_include/vpac/v4/cslr_lse.h>
#include <kernel/dpl/ClockP.h>
#include <kernel/dpl/SemaphoreP.h>
#include <kernel/dpl/CacheP.h>
#include "meter.h"
#include "tone.h"
#include "tuning.h"

/* VPAC3L's local DRU reads the completed CSI slot and writes NV12 in the
 * published arena. Descriptors and both loans survive until completion. */
static Udma_DrvObject dma;
static CameraReport *diagnostics;
static Fvid2_Handle handle;
static SemaphoreP_Object complete;
static Fvid2_Frame inputs[VHWA_M2M_VISS_MAX_INPUTS], outputs[VHWA_M2M_VISS_MAX_OUTPUTS];
static Fvid2_FrameList in, out;
static Vhwa_M2mVissParams params;
static bool initialized, configured;
static volatile uint32_t errors;
static CameraSettings applied;
static bool useH3a;
static unsigned dpcLevel, noiseLevel;
enum { TONE_BITS = 10 };
static const CSL_flexcc_cfgRegs *const colorRegs = (const void *)(
    CSL_VPAC0_IVPAC_TOP_0_CFG_SLV_PAR_VPAC_VISS0_S_VBUSP_MMR_CFG_VISS_TOP_BASE +
    CSL_VPAC_VISS_FLEXCC_CFG_REGS_BASE);
static const CSL_rawfe_cfgRegs *const rawRegs = (const void *)(
    CSL_VPAC0_IVPAC_TOP_0_CFG_SLV_PAR_VPAC_VISS0_S_VBUSP_MMR_CFG_VISS_TOP_BASE +
    CSL_VPAC_VISS_RAWFE_CFG_REGS_BASE);
/* One synchronous VISS request at a time. Allow for a final padded DRU
 * line, and isolate the statistics buffer from cacheable control state. */
static uint16_t statistics[6144] __attribute__((aligned(128)));
_Static_assert(H3A_BYTES + 1024 <= sizeof(statistics), "H3A output capacity");

static void fault(Fvid2_Handle h, uint32_t events, void *data)
{
    (void)h; (void)data;
    errors |= events;
    diagnostics->ispErrors = errors;
}

/* The camera task calls this between jobs. Only crossing the off/on
 * boundary changes line timing; a new sensitivity needs just the RAWFE ioctl. */
static int32_t updateDpc(const CameraSettings *s, bool force)
{
    unsigned level = selectDpc(s,applied.dpc == DPC_AUTO ? diagnostics->dpcActive : DPC_OFF);
    if (!force && level == dpcLevel) return 0;
    diagnostics->stage = 23;
    Rfe_DpcOtfConfig dpc;
    vissDpc(&params,&dpc,level);
    Rfe_Control ctrl = {.module=RFE_MODULE_DPC_OTF,.dpcOtfCfg=&dpc};
    int32_t rc = Fvid2_control(handle,IOCTL_RFE_SET_CONFIG,&ctrl,NULL);
    if (rc) return rc;
    dpcLevel = level;
    uint32_t cfg = rawRegs->OTFDPC_EN;
    bool active = (cfg & CSL_RAWFE_CFG_OTFDPC_EN_EN_MASK) &&
                  !(cfg & CSL_RAWFE_CFG_OTFDPC_EN_DETECT_ONLY_MASK);
    diagnostics->dpcActive = active ? level : DPC_OFF;
    diagnostics->dpcCount = diagnostics->dpcActive ? DPC_COUNT_PENDING : 0;
    diagnostics->stage = 20;
    return 0;
}

static int32_t setNoise(const CameraSettings *s, unsigned level)
{
    static Nsf4v_Config cfg = {.mode=NSF_MODE,.tKnee=NSF_KNEE,.histCfg.inBitWidth=12};
    _Static_assert(NSF4_TN_MAX_SEGMENT == 12 && NSF4_MAX_SCALE == 3 &&
                   FVID2_BAYER_COLOR_COMP_MAX == 4, "unexpected NSF4 profile");
    for (unsigned band = 0; band < NSF4_MAX_SCALE; ++band)
        cfg.tnScale[band] = thresholdScale(band,level);
    cfg.gains[0] = s->red;
    cfg.gains[1] = cfg.gains[2] = s->green;
    cfg.gains[3] = s->blue;
    for (unsigned site = 0; site < 4; ++site) {
        for (unsigned i = 0; i < NSF4_TN_MAX_SEGMENT; ++i) {
            const int32_t *v = noiseCurve[site][i];
            cfg.tnCurve[site][i] = (Nsf4_PwlConfig){v[0],v[1],v[2]};
        }
    }
    return Fvid2_control(handle,IOCTL_NSF4_SET_CONFIG,&cfg,NULL);
}

/* All control writes are serialized with processRequest by the camera task.
 * Avoid reloading the CFA or gamma tables during exposure and WB updates. */
static int32_t applyColor(const CameraSettings *s)
{
    static uint32_t curve[513];
    int32_t rc;
    unsigned level = selectNoise(s,applied.noise == NOISE_AUTO ? noiseLevel : NOISE_OFF);
    bool wbChanged = s->red != applied.red || s->green != applied.green || s->blue != applied.blue;
    /* NSF4 applies the Bayer gains itself. Clear any previous RAWFE gains
     * on entry, then send subsequent WB changes only to the active stage. */
    if (!applied.gamma || (!level && wbChanged)) {
        Rfe_GainOfstConfig white = {.gain={WB_ONE,WB_ONE,WB_ONE,WB_ONE}};
        if (!level) {
            white.gain[0] = s->red;
            white.gain[1] = white.gain[2] = s->green;
            white.gain[3] = s->blue;
        }
        Rfe_Control wb = {.module=RFE_MODULE_GAIN_OFST,.wbConfig=&white};
        if ((rc = Fvid2_control(handle,IOCTL_RFE_SET_CONFIG,&wb,NULL))) return rc;
    }
    if (level && (wbChanged || level != noiseLevel)) {
        if ((rc = setNoise(s,level))) return rc;
    }
    noiseLevel = level;
    diagnostics->noiseLevel = level;
    if (!applied.gamma || s->ccm != applied.ccm) {
        Fcp_CcmConfig ccm = {0};
        cameraMatrix(ccm.weights,s->ccm);
        Fcp_Control matrix = {.module=FCP_MODULE_CCM,.ccm=&ccm};
        if ((rc = Fvid2_control(handle,IOCTL_FCP_SET_CONFIG,&matrix,NULL))) return rc;
    }
    if (s->contrast != applied.contrast || s->gamma != applied.gamma) {
        cameraTone(curve,tone,s);
        Fcp_GammaConfig gamma = {true,TONE_BITS,curve,curve,curve};
        Fcp_Control table = {.module=FCP_MODULE_GAMMA,.gamma=&gamma};
        if ((rc = Fvid2_control(handle,IOCTL_FCP_SET_CONFIG,&table,NULL))) return rc;
    }
    if (!applied.gamma || s->saturation != applied.saturation) {
        Fcp_Rgb2YuvConfig convert = {.weights={{66,129,25}}, .offsets={16,128,128}};
        cameraChroma(convert.weights,s->saturation);
        Fcp_Control yuv = {.module=FCP_MODULE_RGB2YUV,.rgb2Yuv=&convert};
        if ((rc = Fvid2_control(handle,IOCTL_FCP_SET_CONFIG,&yuv,NULL))) return rc;
    }
    applied = *s;
    return 0;
}

/* Single-exposure capture uses the VS input of the RAW front end. */
static int32_t colorPipeline(CameraReport *r)
{
    /* TI's IMX219 contrast LUT ends at 1023. Set the Y8 input width
     * independently of the RAW bit depth and the 8-bit DDR format. */
    static Rfe_PwlConfig pwl = {
        .mask=4095, .offset={-64,-64,-64,-64}, .gain={512,512,512,512}, .outClip=65535
    };
    static Vhwa_LutConfig expand = {true,12,65535,decomp};
    static Vhwa_LutConfig bypass = {false,16,4095,NULL};
    static Fcp_YuvSatLutConfig output = {
        .lumaInputBits=TONE_BITS, .enableLumaLut=false, .enableChromaLut=false, .enableSaturLut=false
    };
    Rfe_Control rfe[] = {
        {.module=RFE_MODULE_PWL3,.pwl3Cfg=&pwl},
        {.module=RFE_MODULE_DECOMP_LUT3,.decomp3Cfg=&expand}
    };
    Fcp_Control fcp[] = {
        {.module=FCP_MODULE_COMPANDING,.inComp=&bypass},
        {.module=FCP_MODULE_CFA,.cfa=&cfa}
    };
    int32_t rc;
    for (unsigned i = 0; i < sizeof(rfe)/sizeof(*rfe); ++i)
        if ((rc = Fvid2_control(handle,IOCTL_RFE_SET_CONFIG,&rfe[i],NULL))) return rc;
    for (unsigned i = 0; i < sizeof(fcp)/sizeof(*fcp); ++i)
        if ((rc = Fvid2_control(handle,IOCTL_FCP_SET_CONFIG,&fcp[i],NULL))) return rc;
    r->yBitsBefore = CSL_FEXT(colorRegs->CFG_2,FLEXCC_CFG_CFG_2_Y8INBITWIDTH);
    Fcp_Control yuv = {.module=FCP_MODULE_YUV_SAT_LUT,.yuvSatLut=&output};
    return Fvid2_control(handle,IOCTL_FCP_SET_CONFIG,&yuv,NULL);
}

static int32_t configureH3a(void)
{
    /* Pre-WB Bayer data, remapped back to linear 10-bit by the IMX219 LUT. */
    Rfe_H3aInConfig input = {.inSel=RFE_H3A_IN_SEL_VSHOFT_FRAME,.shift=0};
    Vhwa_LutConfig lut = {true,16,1023,meterLut};
    Rfe_Control mux = {.module=RFE_MODULE_H3A,.h3aInCfg=&input};
    Rfe_Control table = {.module=RFE_MODULE_H3A_LUT,.h3aLutCfg=&lut};
    H3a_Config grid = {
        .module=H3A_MODULE_AEWB,
        .aewbCfg={
            .winCfg={
                .pos={.startX=GRID_LEFT,.startY=GRID_TOP},
                .width=WINDOW_W,.height=WINDOW_H,.horzCount=GRID_X,.vertCount=GRID_Y,
                .horzIncr=GRID_STEP,.vertIncr=GRID_STEP
            },
            .blackLineVertStart=1040,.blackLineHeight=2,.satLimit=1000,
            .sumShift=SUM_SHIFT,.outMode=H3A_AEWB_OUTPUT_MODE_SUM_ONLY
        }
    };
    int32_t rc = Fvid2_control(handle,IOCTL_RFE_SET_CONFIG,&mux,NULL);
    if (!rc) rc = Fvid2_control(handle,IOCTL_RFE_SET_CONFIG,&table,NULL);
    if (!rc) rc = Fvid2_control(handle,IOCTL_H3A_SET_CONFIG,&grid,NULL);
    if (rc) return rc;
    if (grid.outputSize != H3A_BYTES) return FVID2_EINVALID_PARAMS;
    CacheP_wbInv(statistics,sizeof(statistics),CacheP_TYPE_ALLD);
    return 0;
}

const uint16_t *ispStatistics(void)
{
    if (!useH3a) return NULL;
    CacheP_inv(statistics,sizeof(statistics),CacheP_TYPE_ALLD);
    return statistics;
}

static int32_t finished(Fvid2_Handle h, void *data)
{
    (void)h; (void)data;
    SemaphoreP_post(&complete);
    return FVID2_SOK;
}

static int32_t initIsp(CameraReport *r)
{
    r->stage = 10;
    Udma_InitPrms udma;
    int32_t rc = UdmaInitPrms_init(UDMA_INST_ID_BCDMA_0,&udma);
    if (rc) return rc;
    udma.enableUtc = true;
    /* VPAC has its own completion IRQ. Leave the block-copy VINT free. */
    udma.skipGlobalEventReg = true;
    rc = Udma_init(&dma,&udma);
    if (rc) return rc;
    Vhwa_M2mVissInitParams init = {0};
    Vhwa_m2mVissInitParamsInit(&init);
    init.udmaDrvHndl = &dma;
    init.irqInfo.irqNum = CSLR_MCU_R5FSS0_CORE0_CPU0_INTR_VPAC0_VPAC_LEVEL_0;
    r->stage = 11;
    if ((rc = Vhwa_m2mVissInit(&init))) return rc;
    Vhwa_M2mVissSl2Params sl2 = {0};
    Vhwa_m2mVissSl2ParamsInit(&sl2);
    sl2.inCcsf = FVID2_CCSF_BITS10_UNPACKED16;
    r->stage = 12;
    if ((rc = Vhwa_m2mVissAllocSl2(&sl2))) return rc;
    if ((rc = SemaphoreP_constructBinary(&complete,0))) return rc;
    Vhwa_m2mVissParamsInit(&params);
    params.inFmt.width = WIDTH;
    params.inFmt.height = HEIGHT;
    params.inFmt.pitch[0] = WIDTH*2;
    params.inFmt.ccsFormat = sl2.inCcsf;
    Fvid2_Format *fmt = &params.outPrms[VHWA_M2M_VISS_OUT_YUV420_8B_IDX].fmt;
    fmt->width = fmt->pitch[0] = fmt->pitch[1] = WIDTH;
    fmt->height = HEIGHT;
    initialized = true;
    return 0;
}

/* The SDK skips frame dimensions and LSE/HTS programming when the last
 * completed request used this handle. Closing the sole handle clears that
 * cache. Keep the DRU, SL2 allocation and completion semaphore alive. */
static int32_t replaceHandle(CameraReport *r)
{
    configured = false;
    if (handle) {
        r->stage = VISS_CLOSE;
        int32_t rc = Fvid2_delete(handle,NULL);
        handle = NULL; /* FVID2 releases the channel even on driver error. */
        if (rc) return rc;
    }
    Vhwa_M2mVissCreateArgs args = {0};
    Vhwa_m2mVissCreateArgsInit(&args);
    Fvid2_CbParams cb;
    Fvid2CbParams_init(&cb);
    cb.cbFxn = finished;
    r->stage = 13;
    handle = Fvid2_create(FVID2_VHWA_M2M_VISS_DRV_ID,VHWA_M2M_VISS_DRV_INST0,&args,NULL,&cb);
    return handle ? FVID2_SOK : FVID2_EFAIL;
}

static int32_t setOutputs(CameraReport *r, bool h3a)
{
    r->stage = 14;
    params.outPrms[VHWA_M2M_VISS_OUT_H3A_IDX].enable = h3a;
    params.outPrms[VHWA_M2M_VISS_OUT_H3A_IDX].fmt.dataFormat = FVID2_DF_RAW;
    int32_t rc = Fvid2_control(handle,IOCTL_VHWA_M2M_VISS_SET_PARAMS,&params,NULL);
    if (!rc && h3a) {
        r->stage = 21;
        rc = configureH3a();
    }
    if (!rc) useH3a = h3a;
    return rc;
}

static int32_t setFormat(CameraReport *r, const CameraSettings *s, bool h3a)
{
    vissPath(&params,s);
    int32_t rc = setOutputs(r,h3a);
    if (rc && h3a) {
        ++r->meterErrors;
        rc = setOutputs(r,false);
    }
    return rc;
}

static bool filtersChanged(const CameraSettings *s)
{
    return params.enableDpc != (s->dpc != DPC_OFF) || params.enableNsf4 != (s->noise != NOISE_OFF);
}

static int32_t configure(CameraReport *r, const CameraSettings *s, bool h3a)
{
    int32_t rc;
    bool newPath = !configured || useH3a != h3a || filtersChanged(s);
    if (newPath) {
        if ((rc = replaceHandle(r))) return rc;
        if ((rc = setFormat(r,s,h3a))) return rc;
    }
    /* The selected sensitivity may also have changed while stopped. */
    if ((rc = updateDpc(s,true))) return rc;
    if (newPath) {
        if ((rc = colorPipeline(r))) return rc;
        r->stage = VISS_CALLBACK;
        Viss_ErrEventParams events = {.errEvents=VHWA_VISS_ALL_ERR_EVENTS & ~VHWA_VISS_WDTIMER_ERR,
                                      .cbFxn=fault,.appData=r};
        if ((rc = Fvid2_control(handle,IOCTL_VHWA_M2M_VISS_REGISTER_ERR_CB,&events,NULL))) return rc;
        configured = true;
    }
    r->stage = 20;
    /* A prior stream might have used sensor bars or failed partway through
     * a control update. Reapply the entire selected profile on each start. */
    applied = (CameraSettings){0};
    if ((rc = applyColor(s))) return rc;
    r->colorConfig = colorRegs->CFG_2;
    r->yBitsAfter = CSL_FEXT(r->colorConfig,FLEXCC_CFG_CFG_2_Y8INBITWIDTH);
    return 0;
}

int32_t ispAdjust(const CameraSettings *s)
{
    /* Keep a RAW metering fallback until the next stream start. */
    if (filtersChanged(s)) return configure(diagnostics,s,useH3a);
    int32_t rc = updateDpc(s,false);
    if (rc) return rc;
    return applyColor(s);
}

int32_t ispOpen(CameraReport *r, const CameraSettings *s)
{
    diagnostics = r;
    if (!initialized) {
        int32_t rc = initIsp(r);
        if (rc) return rc;
    }
    return configure(r,s,s->h3a);
}

static int32_t failedJob(unsigned stage, int32_t rc, uint64_t start)
{
    const uintptr_t base = CSL_VPAC0_IVPAC_TOP_0_CFG_SLV_PAR_VPAC_VISS0_S_VBUSP_MMR_CFG_VISS_TOP_BASE;
    const CSL_viss_topRegs *top = (const void *)(base+CSL_VPAC_VISS_VISS_TOP_REGS_BASE);
    const CSL_lseRegs *lse = (const void *)(base+CSL_VPAC_VISS_LSE_REGS_BASE);
    CameraReport *r = diagnostics;
    r->failure = (VissFailure){
        .stage=stage, .elapsedUs=ClockP_getTimeUsec()-start,
        .cfaMode=params.cfa_mode, .cfaRegister=rawRegs->CFA_CFG, .dpc=rawRegs->OTFDPC_EN,
        .control=top->VISS_CNTL, .rawStatus=rawRegs->RAWFE_INT_STAT,
        .noiseStatus=top->NSF4V_INT_STAT, .topStatus=top->VISS_INT_STAT,
        .lseError=lse->STATUS_ERROR, .lseIdle=lse->STATUS_IDLE_MODE
    };
    sharedFence();
    r->stage = stage;
    return rc;
}

int32_t ispProcess(FrameHandle raw, FrameHandle video)
{
    Fvid2FrameList_init(&in);
    Fvid2FrameList_init(&out);
    in.numFrames = VHWA_M2M_VISS_MAX_INPUTS;
    out.numFrames = VHWA_M2M_VISS_MAX_OUTPUTS;
    for (unsigned i = 0; i < in.numFrames; ++i) {
        in.frames[i] = &inputs[i];
        inputs[i].addr[0] = (uintptr_t)framePixels(raw);
    }
    for (unsigned i = 0; i < out.numFrames; ++i) out.frames[i] = &outputs[i];
    Fvid2_Frame *dst = out.frames[VHWA_M2M_VISS_OUT_YUV420_8B_IDX];
    dst->addr[0] = (uintptr_t)framePixels(video);
    dst->addr[1] = dst->addr[0]+WIDTH*HEIGHT;
    out.frames[VHWA_M2M_VISS_OUT_H3A_IDX]->addr[0] = useH3a ? (uintptr_t)statistics : 0;
    uint64_t start = ClockP_getTimeUsec();
    int32_t rc = Fvid2_processRequest(handle,&in,&out,FVID2_TIMEOUT_NONE);
    if (rc) return failedJob(VISS_SUBMIT,rc,start);
    rc = SemaphoreP_pend(&complete,ClockP_usecToTicks(150000));
    if (rc) return failedJob(VISS_WAIT,rc,start);
    rc = Fvid2_getProcessedRequest(handle,&in,&out,FVID2_TIMEOUT_NONE);
    if (rc) return failedJob(VISS_DEQUEUE,rc,start);
    if (errors) return failedJob(VISS_EVENT,FVID2_EFAIL,start);
    if (diagnostics->dpcActive)
        diagnostics->dpcCount = rawRegs->OTFDPC_COUNT & CSL_RAWFE_CFG_OTFDPC_COUNT_COUNT_MASK;
    return 0;
}
