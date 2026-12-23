#include "network.h"
#include <itidl_ti.h>
#include <drivers/hw_include/cslr_soc.h>
#include <drivers/udma.h>
#include <kernel/dpl/CacheP.h>
#include <kernel/dpl/HwiP.h>
#include <kernel/nortos/dpl/c75/csl_clec.h>
#include <string.h>
#include <stdarg.h>

/* No debugger-hosted stdio or UART from a masked TIDL call. */
static volatile uint32_t *lastLayer;
static int32_t layerTrace(const char *format, va_list args)
{
    if (lastLayer && !strcmp(format,"Processing Layer # - %4d\n"))
        *lastLayer = (uint32_t)va_arg(args,int);
    return 0;
}

/* Keep the verified DDR cache pristine. TIDL adjusts network offsets. */
static const sTIDL_IOBufDesc_t *io;
static Inference *owner;
static Udma_DrvObject dma;
static TIDL_CreateParams params;
static IALG_MemRec memory[64];
static TIDL_InArgs inputArgs;
static TIDL_outArgs outputArgs;
static IVISION_BufDesc input, output[2];
static IVISION_BufDesc *in = &input, *out[] = {&output[0], &output[1]};
static IVISION_InBufs inputs = {sizeof(inputs),1,&in};
static IVISION_OutBufs outputs = {sizeof(outputs),1,out};

static int32_t startDma(void)
{
    /* TI's J722S C7x_1 routing: DRU local events 128..143 are polled
     * by DmaUtilsAutoInc3d as C75 events 32..47. */
    CSL_ClecEventConfig config = {0};
    config.evtSendEnable = true;
    config.rtMap = CSL_CLEC_RTMAP_CPU_ALL;
    for (unsigned i = 0; i < 16; ++i) {
        config.c7xEvtNum = 32+i;
        CSL_clecConfigEvent((CSL_CLEC_EVTRegs *)CSL_C7X256V0_CLEC_BASE,128+i,&config);
    }
    Udma_InitPrms init;
    int32_t rc = UdmaInitPrms_init(UDMA_INST_ID_0,&init);
    if (rc) return rc;
    init.enableUtc = true;
    return Udma_init(&dma,&init);
}

/* Only one network owns these arenas at a time. TIDL calls MAIN L2
 * "L3" on J722S. Reserve the writable copy from the same bounded arena. */
static void tensor(IVISION_BufDesc *d, void *data, int id, int width, int height, int channels)
{
    d->numPlanes = 1;
    d->reserved[0] = d->bufferId = id;
    d->bufPlanes[0].buf = data;
    d->bufPlanes[0].width = d->bufPlanes[0].frameROI.width = width;
    d->bufPlanes[0].height = height*channels;
    d->bufPlanes[0].frameROI.height = height;
}

static int32_t allocate(Inference *r, Arena cached, bool localOutputs)
{
    Arena l1 = {0x7f03c000,0x7f040000}, l2 = {0x7f000000,0x7f03c000};
    Arena l3 = {0x7e000000,0x7e200000};
    Arena uncached = r->uncached;
    int n = TIDL_VISION_FXNS.ialg.algNumAlloc();
    if (n <= 0 || n > (int)(sizeof(memory)/sizeof(memory[0]))) return -101;
    int32_t rc = TIDL_VISION_FXNS.ialg.algAlloc((IALG_Params *)&params,NULL,memory);
    if (rc) return rc;
    for (int i = 0; i < n; ++i) {
        IALG_MemRec *m = &memory[i];
        Arena *arena;
        switch (m->space) {
        case IALG_DARAM0: arena = &l1; break;
        case IALG_DARAM1: arena = &l2; break;
        case IALG_SARAM0: arena = &l3; break;
        case IALG_EXTERNAL: arena = &cached; break;
        case IALG_EXTERNAL_NON_CACHEABLE: arena = &uncached; break;
        default: return -102;
        }
        m->base = arenaReserve(arena,m->size,m->alignment);
        if (!m->base) return -200-i;
    }
    /* Both tensor sizes include the guard channels in TI's IO descriptor. */
    size_t inputBytes = io->inBufSize[0]*(io->inElementType[0] == TIDL_SinglePrecFloat ? sizeof(float) : 1);
    void *src = arenaReserve(&cached,inputBytes,128);
    if (!src) return -103;
    memset(src,0,inputBytes);
    tensor(&input,src,io->inDataId[0],io->inWidth[0],io->inHeight[0],3);
    r->input = (Tensor){src,inputBytes,io->inWidth[0],io->inHeight[0],3,io->inChannelPitch[0],
                        io->inElementType[0] == TIDL_SinglePrecFloat};
    outputs.numBufs = io->numOutputBuf;
    for (unsigned i = 0; i < outputs.numBufs; ++i) {
        size_t bytes = io->outBufSize[i]*(io->outElementType[i] == TIDL_SinglePrecFloat ? sizeof(float) : 1);
        /* Prefer local SRAM for small output tensors. Leave the TIDL
         * allocator first claim on all local scratch space. */
        void *dst = localOutputs ? arenaReserve(&l3,bytes,128) : NULL;
        if (!dst && localOutputs) dst = arenaReserve(&l2,bytes,128);
        if (!dst) dst = arenaReserve(&cached,bytes,128);
        if (!dst) return -103;
        memset(dst,0,bytes);
        tensor(&output[i],dst,io->outDataId[i],io->outWidth[i],io->outHeight[i],1);
        r->output[i] = (Tensor){dst,bytes,io->outWidth[i],io->outHeight[i],1,io->outChannelPitch[i],
                                io->outElementType[i] == TIDL_SinglePrecFloat};
    }
    r->cachedBytes = cached.next-r->cached.next;
    r->uncachedBytes = uncached.next-r->uncached.next;
    return 0;
}

int32_t networkClose(Inference *engine)
{
    if (!owner) return 0;
    if (owner != engine) return -100;
    uintptr_t key = HwiP_disable();
    int32_t rc = TIDL_VISION_FXNS.ialg.algFree((IALG_Handle)memory[0].base,memory);
    CacheP_wbInvAll(CacheP_TYPE_L1D);
    HwiP_restore(key);
    if (!rc) {
        owner = NULL;
        engine->input.data = NULL;
        engine->outputCount = 0;
    }
    return rc;
}

int32_t networkOpen(Inference *r, const ModelDescriptor *model, volatile uint32_t *stage)
{
    static bool dmaReady;
    if (!r || !stage || !model) return -100;
    *stage = AI_DMA;
    int32_t rc = networkClose(r);
    if (rc) return rc;
    if (!dmaReady) {
        rc = startDma();
        dmaReady = !rc;
    }
    if (rc) return rc;
    *stage = AI_MODEL;
    if (!model->network || !model->io || model->ioBytes < sizeof(*io) ||
        model->networkBytes < sizeof(sTIDL_Network_t) ||
        !model->width || !model->height || !model->outWidth || !model->outHeight ||
        (uint64_t)model->width*model->height > INT32_MAX/16 ||
        (uint64_t)model->outWidth*model->outHeight > INT32_MAX/8 ||
        model->secondaryWidth > INT32_MAX/12) return -100;
    io = model->io;
    Arena cached = r->cached;
    sTIDL_Network_t *net = arenaReserve(&cached,model->networkBytes,4096);
    if (!net) return -103;
    memcpy(net,model->network,model->networkBytes);
    int pixels = model->width*model->height;
    int results = model->outWidth*model->outHeight;
    if (net->netVersion != TIDL_NET_VERSION_FW_ACTIVE ||
        io->numCores != 1 || io->inferenceMode != TIDL_inferenceModeDefault ||
        io->numInputBuf != 1 || io->inElementType[0] != (model->floatInput ? TIDL_SinglePrecFloat : TIDL_UnsignedChar) ||
        io->inWidth[0] != model->width || io->inHeight[0] != model->height || io->inNumChannels[0] != 3 ||
        io->inChannelPitch[0] != pixels || io->inBufSize[0] != 4*pixels ||
        io->numOutputBuf != (model->secondaryWidth ? 2 : 1) ||
        io->outElementType[0] != (model->floatOutput ? TIDL_SinglePrecFloat : TIDL_UnsignedChar) ||
        io->outWidth[0] != model->outWidth || io->outHeight[0] != model->outHeight ||
        io->outChannelPitch[0] != results || io->outBufSize[0] != 2*results)
        return -100;
    if (model->configure && !model->configure(net)) return -100;
    if (model->secondaryWidth && (io->outElementType[1] != TIDL_SinglePrecFloat ||
        io->outWidth[1] != model->secondaryWidth || io->outHeight[1] != 1 ||
        io->outBufSize[1] != 3*model->secondaryWidth)) return -100;
    memset(memory,0,sizeof(memory));
    memset(&params,0,sizeof(params));
    memset(&outputArgs,0,sizeof(outputArgs));
    TIDL_createParamsInit(&params);
    params.net = net;
    lastLayer = r->lastLayer;
    params.TIDLVprintf = layerTrace;
    params.traceLogLevel = lastLayer ? 2 : 0;
    params.isInbufsPaded = 1;
    params.udmaDrvObj = &dma;
    inputArgs.iVisionInArgs.size = sizeof(inputArgs);
    inputArgs.numInBufs = 1;
    outputArgs.iVisionOutArgs.size = sizeof(outputArgs);
    *stage = AI_ALLOC;
    rc = allocate(r,cached,model->preferLocalOutputs);
    if (rc) return rc;
    *stage = AI_INIT;
    uintptr_t key = HwiP_disable();
    rc = TIDL_VISION_FXNS.ialg.algInit((IALG_Handle)memory[0].base,memory,NULL,(IALG_Params *)&params);
    HwiP_restore(key);
    if (!rc) {
        owner = r;
        r->outputCount = outputs.numBufs;
    }
    return rc;
}

int32_t networkRun(Inference *engine)
{
    if (!engine || engine != owner) return -100;
    /* Match TI's single-instance, non-preemptive J722S DSP kernel. Use
     * the shared GTC for timings; the scheduler tick may be masked here. */
    if (engine->phase) *engine->phase = 1;
    uintptr_t key = HwiP_disable();
    CacheP_wbInvAll(CacheP_TYPE_L1D);
    if (engine->phase) *engine->phase = 2;
    int32_t rc = TIDL_VISION_FXNS.algProcess((IVISION_Handle)memory[0].base,&inputs,&outputs,
                          (IVISION_InArgs *)&inputArgs,(IVISION_OutArgs *)&outputArgs);
    if (engine->phase) *engine->phase = 3;
    CacheP_wbInvAll(CacheP_TYPE_L1D);
    HwiP_restore(key);
    if (engine->phase) *engine->phase = 0;
    return rc;
}
