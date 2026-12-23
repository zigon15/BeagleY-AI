#include "camera.h"
#include "pattern.h"
#include "imx219.h"
#include "meter.h"
#include "gtc_time.h"
#include "ti_drivers_config.h"
#include "ti_drivers_open_close.h"
#include "FreeRTOS.h"
#include "task.h"
#include <drivers/csirx.h>
#include <drivers/sciclient.h>
#include <kernel/dpl/ClockP.h>
#include <kernel/dpl/SemaphoreP.h>

/* One owner of all driver calls. A DMA callback only wakes this task. */
static StaticTask_t control;
static StackType_t stack[6144] __attribute__((aligned(32)));
static SemaphoreP_Object wake;
static bool wakeReady;
static Camera *source;
static CameraReport *report;
static FrameStore *frames;
static Udma_DrvObject dma;
static Fvid2_Handle capture;
static Fvid2_Frame buffers[FRAME_SLOTS];
static FrameHandle queued[FRAME_SLOTS];
static Csirx_CreateParams config;
static uint8_t dropLine[WIDTH*2] __attribute__((aligned(128)));
static bool streaming, captureFault, ispFault, rawOnly, sensorBars;
static CameraSettings live;
static CameraFit fit;
static uint32_t lastFrame, sampleStart, sampleCount, hz;
extern volatile unsigned cameraPhyTimeout;

static bool transfer(uint8_t *bytes, unsigned length, uint8_t *response)
{
    I2C_Transaction t;
    I2C_Transaction_init(&t);
    t.targetAddress = 0x10;
    t.writeBuf = bytes;
    t.writeCount = length;
    t.readBuf = response;
    t.readCount = response ? 2 : 0;
    t.timeout = ClockP_usecToTicks(50000);
    return gI2cHandle[CAM_I2C] && I2C_transfer(gI2cHandle[CAM_I2C],&t) == SystemP_SUCCESS;
}

static bool writeReg(uint16_t reg, uint8_t v)
{
    uint8_t bytes[] = {reg>>8,reg,v};
    return transfer(bytes,sizeof(bytes),NULL);
}

static void powerDown(void)
{
    GPIO_pinWriteLow(CAM_ENABLE_BASE_ADDR,CAM_ENABLE_PIN);
    ClockP_usleep(2000);
}

static bool probe(void)
{
    report->stage = 1;
    report->sensor = 0;
    uint8_t id[2];
    powerDown();
    GPIO_pinWriteHigh(CAM_ENABLE_BASE_ADDR,CAM_ENABLE_PIN);
    ClockP_usleep(10000);
    uint8_t address[] = {0,0};
    if (!transfer(address,sizeof(address),id)) return false;
    report->sensor = (id[0]<<8) | id[1];
    if (report->sensor != 0x219) return false;
    /* IMX219 needs a stream-to-standby transition to enter LP-11. */
    if (!writeReg(0x0100,1)) return false;
    ClockP_usleep(200);
    if (!writeReg(0x0100,0)) return false;
    ClockP_usleep(200);
    return true;
}

static int32_t completion(Fvid2_Handle h, void *context)
{
    (void)h; (void)context;
    SemaphoreP_post(&wake);
    return FVID2_SOK;
}

void cameraWake(void)
{
    if (wakeReady) SemaphoreP_post(&wake);
}

static uint64_t captureTime(void *context)
{
    (void)context;
    return gtcCount();
}

static void counters(void)
{
    Csirx_InstStatus status;
    Csirx_instStatusInit(&status);
    if (!Fvid2_control(capture,IOCTL_CSIRX_GET_INST_STATUS,&status,NULL)) {
        report->drops = status.dropCount[0];
        report->crc = status.crcCount;
        report->ecc = status.eccCount;
        report->overflows = status.overflowCount+status.frontFIFOOvflCount+status.strmFIFOOvflCount[0];
    }
}

static int32_t power(unsigned device)
{
    return Sciclient_pmSetModuleState(device,TISCI_MSG_VALUE_DEVICE_SW_STATE_ON,
                                     TISCI_MSG_FLAG_AOP,1000000);
}

static int32_t openReceiver(void)
{
    if (captureFault) return -1;
    if (capture) return 0;
    report->stage = 3;
    int32_t rc = power(TISCI_DEV_CSI_RX_IF0);
    if (rc || (rc = power(TISCI_DEV_DPHY_RX0))) return rc;
    report->stage = 4;
    Udma_InitPrms init;
    if ((rc = Fvid2_init(NULL)) ||
        (rc = UdmaInitPrms_init(UDMA_INST_ID_BCDMA_1,&init))) return rc;
    /* CSIRX registers its own master completion event on the one MCU VINT.
     * Don't let the optional UDMA-wide master reserve it first. */
    init.skipGlobalEventReg = true;
    if ((rc = Udma_init(&dma,&init))) return rc;
    report->stage = 5;
    Csirx_InitParams params;
    Csirx_initParamsInit(&params);
    params.drvHandle = &dma;
    if ((rc = Csirx_init(&params))) return rc;
    Csirx_createParamsInit(&config);
    config.numCh = 1;
    config.chCfg[0].chId = 0;
    config.chCfg[0].chType = CSIRX_CH_TYPE_CAPT;
    config.chCfg[0].vcNum = 0;
    config.chCfg[0].inCsiDataType = FVID2_CSI2_DF_RAW10;
    config.chCfg[0].outFmt.width = WIDTH;
    config.chCfg[0].outFmt.height = HEIGHT;
    config.chCfg[0].outFmt.pitch[0] = rawFormat.stride;
    config.chCfg[0].outFmt.dataFormat = FVID2_DF_RAW;
    config.chCfg[0].outFmt.ccsFormat = FVID2_CCSF_BITS10_UNPACKED16;
    config.instCfg.enableCsiv2p0Support = true;
    config.instCfg.numDataLanes = 2;
    config.instCfg.enableErrbypass = false;
    config.instCfg.enableStrm[CSIRX_CAPT_STREAM_ID] = true;
    config.frameDropBufLen = sizeof(dropLine);
    config.frameDropBuf = (uintptr_t)dropLine;
    Fvid2_CbParams cb;
    Fvid2CbParams_init(&cb);
    cb.cbFxn = completion;
    cb.appData = report;
    Csirx_CreateStatus status = {0};
    report->stage = 6;
    capture = Fvid2_create(CSIRX_CAPT_DRV_ID,CSIRX_INSTANCE_ID_0,&config,&status,&cb);
    if (!capture || status.retVal) return status.retVal ? status.retVal : -1;
    Csirx_DPhyCfg phy;
    Csirx_initDPhyCfg(&phy);
    phy.inst = CSIRX_INSTANCE_ID_0;
    phy.leftLaneBandSpeed = phy.rightLaneBandSpeed = CSIRX_LANE_BAND_SPEED_880_TO_1040_MBPS;
    report->stage = 7;
    rc = Fvid2_control(capture,IOCTL_CSIRX_SET_DPHY_CONFIG,&phy,NULL);
    if (rc || cameraPhyTimeout) return rc ? rc : -2;
    report->stage = 8;
    Fvid2_TimeStampParams time = {.timeStampFxn=captureTime};
    if ((rc = Fvid2_control(capture,FVID2_REGISTER_TIMESTAMP_FXN,&time,NULL))) return rc;
    Csirx_EventPrms errors;
    Csirx_eventPrmsInit(&errors);
    return Fvid2_control(capture,IOCTL_CSIRX_REGISTER_EVENT,&errors,NULL);
}

static int32_t refill(void)
{
    Fvid2_FrameList list;
    Fvid2FrameList_init(&list);
    for (;;) {
        FrameHandle h = frameBegin(frames,RAW_CAPTURE,rawFormat);
        if (!h.generation) break;
        queued[h.slot] = h;
        Fvid2_Frame *f = &buffers[h.slot];
        f->addr[0] = (uintptr_t)framePixels(h);
        f->chNum = 0;
        f->appData = &queued[h.slot];
        list.frames[list.numFrames++] = f;
    }
    if (!list.numFrames) return 0;
    sharedFence();
    int32_t rc = Fvid2_queue(capture,&list,0);
    if (rc) captureFault = true; /* partial queue: never recycle uncertain slots */
    return rc;
}

static int32_t stop(void)
{
    frameUnpublish(frames,VIDEO);
    frameUnpublish(frames,RAW_CAPTURE);
    report->fps10 = 0;
    report->fitPhase = FIT_IDLE;
    report->fitMs = report->fitFrames = 0;
    report->dpcActive = report->dpcCount = report->noiseLevel = 0;
    report->bars = sensorBars = false;
    report->settings = live;
    if (!streaming) return 0;
    streaming = false;
    counters();
    /* IMX219 applies standby at a frame boundary. Cutting power while a
     * packet is still in flight leaves CRC/ECC errors on the next stream.
     * Keep the receiver and all its loans alive for one 30 Hz frame plus
     * tick margin, then stop the receiver before dropping XCLR. */
    bool standby = writeReg(0x0100,0);
    if (standby) vTaskDelay(pdMS_TO_TICKS(36)+1);
    else powerDown();
    int32_t rc = Fvid2_stop(capture,NULL);
    if (standby) powerDown();
    if (rc) {
        captureFault = true;
        return rc;
    }
    Fvid2_FrameList list;
    Fvid2FrameList_init(&list);
    while (Fvid2_dequeue(capture,&list,0,FVID2_TIMEOUT_NONE) == FVID2_SOK) {
        for (unsigned i = 0; i < list.numFrames; ++i) {
            FrameHandle *h = list.frames[i]->appData;
            frameCancel(frames,*h);
            *h = (FrameHandle){0};
        }
        Fvid2FrameList_init(&list);
    }
    for (unsigned i = 0; i < FRAME_SLOTS; ++i)
        if (queued[i].generation) captureFault = true;
    return captureFault ? -1 : 0;
}

/* The camera task is the only writer. Update between completed VISS jobs.
 * Write both integration bytes in one I2C transfer, and skip changes that
 * round to the same hardware register values. */
static int32_t applySettings(const CameraSettings *next)
{
    if (streaming && !sensorBars) {
        report->stage = 22;
        unsigned lines = exposureLines(next->exposure);
        if (lines != exposureLines(live.exposure)) {
            uint8_t bytes[] = {0x01,0x5a,lines>>8,lines};
            if (!transfer(bytes,sizeof(bytes),NULL)) return -1;
        }
        if (gainCode(next->gain) != gainCode(live.gain) && !sensorGain(writeReg,next->gain))
            return -1;
        if (!rawOnly) {
            report->stage = 20;
            int32_t rc = ispAdjust(next);
            if (rc) {
                /* A failed close leaves the driver ownership uncertain. */
                if (report->stage == VISS_CLOSE) ispFault = true;
                return rc;
            }
        }
    }
    live = *next;
    report->settings = live;
    report->stage = 0;
    return 0;
}

static void publishFit(void)
{
    report->fitMs = fit.elapsedMs;
    report->fitFrames = fit.elapsedFrames;
    report->fitPhase = fit.phase;
}

static int32_t updateControls(void)
{
    if (sensorBars) return 0;
    uint32_t start = gtcLow();
    Meter meter;
    CameraReading reading = {0};
    const uint16_t *stats = ispStatistics();
    if (!meterFrame(&meter,&reading,frames,report->captured,stats)) {
        ++report->meterErrors;
        return 0;
    }
    if (stats && !reading.h3a) ++report->meterErrors;
    CameraSettings next = live;
    adjustCamera(&fit,&next,&meter,&reading,report->captured,ClockP_getTimeUsec());
    int32_t rc = applySettings(&next);
    publishFit();
    reading.usec = gtcToUsec(gtcLow()-start,hz);
    report->reading = reading;
    ++report->samples;
    return rc;
}

static int32_t pattern(bool gray)
{
    /* Exercise NV12, chroma order and DSS without powering the sensor. */
    FrameHandle h = frameBegin(frames,VIDEO,videoFormat);
    if (!h.generation) return -1;
    nv12Pattern(framePixels(h),gray);
    if (!framePublishCpu(frames,h,0,gtcLow())) return -1;
    report->state = CAMERA_PATTERN;
    return 0;
}

static int32_t command(unsigned action)
{
    if (action >= SET_EXPOSURE) {
        CameraSettings next = live;
        if (sensorBars || (action == SET_METER && streaming) ||
            !cameraSetting(&next,action,report->value)) return -1;
        bool wrote = sensorChanged(&live,&next);
        int32_t rc = applySettings(&next);
        if (!rc && streaming && !rawOnly && action != SET_DPC && action != SET_NOISE) {
            bool pending = fit.pending;
            uint32_t last = fit.lastWrite;
            startFit(&fit,ClockP_getTimeUsec(),report->captured,live.automatic != 0);
            fit.pending = wrote || pending;
            fit.lastWrite = wrote ? report->captured : last;
            publishFit();
        }
        return rc;
    }
    report->stage = 0;
    int32_t rc = stop();
    report->state = CAMERA_IDLE;
    if (rc || action == STOP_CAMERA) return rc;
    if (action == VIDEO_BARS || action == VIDEO_GRAY) return pattern(action == VIDEO_GRAY);
    report->state = CAMERA_STARTING;
    if (!probe()) return -1;
    if (action == PROBE_SENSOR) {
        powerDown();
        report->state = CAMERA_PROBED;
        return 0;
    }
    report->ispUs = report->latencyUs = 0;
    report->samples = report->meterErrors = 0;
    report->reading = (CameraReading){0};
    sensorBars = action == SENSOR_BARS;
    CameraSettings settings = sensorBars ? cameraDefaults(true) : live;
    report->settings = settings;
    report->bars = sensorBars;
    report->stage = 2;
    if (!sensorConfigure(writeReg,sensorBars,settings.exposure,settings.gain)) return -1;
    if ((rc = openReceiver())) {
        captureFault = true;
        return rc;
    }
    rawOnly = action == RAW_ONLY;
    if (!rawOnly) {
        report->stage = 9;
        if (ispFault) return -1;
        if ((rc = power(TISCI_DEV_VPAC0)) || (rc = ispOpen(report,&settings))) {
            ispFault = true;
            return rc;
        }
    }
    report->stage = 15;
    if ((rc = refill()) || (rc = Fvid2_start(capture,NULL))) {
        captureFault = true;
        return rc;
    }
    streaming = true;
    report->stage = 16;
    if (!writeReg(0x0100,1)) return -1;
    if (!rawOnly && !sensorBars) {
        startFit(&fit,ClockP_getTimeUsec(),report->captured,live.automatic != 0);
        publishFit();
    }
    lastFrame = sampleStart = gtcLow();
    sampleCount = report->captured;
    return 0;
}

static int32_t receive(void)
{
    Fvid2_FrameList list;
    Fvid2FrameList_init(&list);
    uint32_t now = gtcLow();
    int32_t rc = Fvid2_dequeue(capture,&list,0,FVID2_TIMEOUT_NONE);
    if (rc || !list.numFrames) {
        if (now-lastFrame > hz/2) {
            report->stage = 17;
            return rc ? rc : -1;
        }
        return refill();
    }
    unsigned good = 0;
    for (unsigned i = 0; i < list.numFrames; ++i) {
        Fvid2_Frame *f = list.frames[i];
        FrameHandle *h = f->appData;
        if (f->status == FVID2_FRAME_STATUS_COMPLETED) {
            lastFrame = now;
            framePublish(frames,*h,++report->captured,(uint32_t)f->timeStamp64);
            ++good;
        } else {
            ++report->errors;
            frameCancel(frames,*h);
        }
        *h = (FrameHandle){0};
    }
    report->stage = 18;
    if ((rc = refill())) return rc;
    if (!good) return now-lastFrame > hz/2 ? -1 : 0;
    if (now-sampleStart >= hz) {
        counters();
        report->fps10 = (report->captured-sampleCount)*10ULL*hz/(now-sampleStart);
        sampleCount = report->captured;
        sampleStart = now;
    }
    if (!rawOnly) {
        report->skipped += good-1;
        report->stage = 19;
        uint32_t start = gtcLow(), skipped = report->skipped;
        if ((rc = processLatest(frames,report,ispProcess))) {
            ispFault = true;
            return rc;
        }
        if (skipped == report->skipped) {
            report->ispUs = gtcToUsec(gtcLow()-start,hz);
            uint32_t n = report->ispFrames;
            report->ispTotalUs[(n+1)&1] = report->ispTotalUs[n&1]+report->ispUs;
            sharedFence();
            report->ispFrames = n+1;
            cameraPublish(source,VIDEO,n+1);
            if ((rc = updateControls())) return rc;
        }
    }
    report->stage = 0;
    report->state = CAMERA_LIVE;
    return 0;
}

static void cameraTask(void *arg)
{
    (void)arg;
    portTASK_USES_FLOATING_POINT();
    for (;;) {
        SemaphoreP_pend(&wake,streaming ? ClockP_usecToTicks(50000) : SystemP_WAIT_FOREVER);
        uint32_t request = report->request;
        bool requested = request != report->done;
        if (!requested && !streaming) continue;
        sharedFence();
        int32_t rc = requested ? command(report->action) : receive();
        if (rc) {
            report->code = rc;
            ++report->errors;
            stop();
            powerDown();
            report->state = CAMERA_FAILED;
        } else if (requested) {
            report->code = 0;
            if (!streaming) report->stage = 0;
        }
        if (requested) {
            sharedFence();
            report->done = request;
        }
    }
}

bool cameraTaskStart(Camera *camera)
{
    if (source || !camera || !camera->frames || !camera->report || !frameLayoutValid()) return false;
    source = camera;
    frames = camera->frames;
    report = camera->report;
    hz = gtcFrequency();
    live = cameraDefaults(false);
    report->settings = live;
    if (!hz || SemaphoreP_constructBinary(&wake,0)) return false;
    wakeReady = true;
    camera->active = true;
    return xTaskCreateStatic(cameraTask,"camera",6144,NULL,configMAX_PRIORITIES-3,stack,&control) != NULL;
}
