#include "ipc.h"
#include "pairing.h"
#include "network.h"
#include "vision_ops.h"
#include "model_files.h"
#include "memory_layout.h"
#include "detection_layer.h"
#include "gtc_time.h"
#include "ti_drivers_config.h"
#include "ti_board_config.h"
#include <drivers/ipc_notify.h>
#include <kernel/dpl/SemaphoreP.h>
#include <kernel/nortos/dpl/c75/Exception_c75.h>
#include "FreeRTOS.h"
#include "task.h"

static SemaphoreP_Object wake;
static uint32_t hz;
static AiReport *const ai = &MAILBOX->ai;
static Inference engine = {.phase=&MAILBOX->phase,.lastLayer=&MAILBOX->lastLayer};

/* Called only if the SDK is still waiting on a DRU event after millions
 * of polls. Do not acknowledge an event or reuse these buffers on timeout. */
void recordDruTimeout(int channel, uint64_t expected, uint64_t actual)
{
    MAILBOX->faultPc = channel;
    MAILBOX->faultCode = expected>>32;
    MAILBOX->faultAddress = actual>>32;
    ai->failedAt = ai->state;
    ai->error = -110;
    barrier();
    ai->state = AI_FAILED;
    for (;;) {}
}

/* Called by the SDK exception hook with the C75 scheduler stopped. Keep
 * all buffers pinned. WKUP can report the fault and issue a warm reset. */
void recordDspFault(void)
{
    Exception_Status status;
    Exception_getLastStatus(&status);
    MAILBOX->faultPc = status.nrp;
    MAILBOX->faultCode = status.ierr;
    MAILBOX->faultAddress = status.iear;
    ai->failedAt = ai->state;
    ai->error = -109;
    barrier();
    ai->state = AI_FAILED;
}

static bool configureDetector(void *copy) { return configureDetections(copy); }

static int32_t selectModel(unsigned scene)
{
    unsigned id = modelId(scene);
    const VisionModel *m = visionModel(scene);
    ModelDescriptor model = {
        .network = (const void *)(id == YOLO ? MODEL_YOLO_ADDR : MODEL_NET_ADDR),
        .io = (const void *)(id == YOLO ? MODEL_YOLO_IO_ADDR : MODEL_IO_1_ADDR),
        .networkBytes = id == YOLO ? MODEL_YOLO_BYTES : MODEL_NET_BYTES,
        .ioBytes = id == YOLO ? MODEL_YOLO_IO_BYTES : MODEL_IO_1_BYTES,
        .width=m->width,.height=m->height,.outWidth=m->outWidth,.outHeight=m->outHeight,
        .secondaryWidth=m->twoOutputs ? YOLO_ROWS : 0,
        .floatInput=m->floatInput,.floatOutput=m->floatOutput,
        .preferLocalOutputs=m->twoOutputs || id == POSE || id == POSE6D,
        .configure=m->twoOutputs || id == POSE || id == POSE6D ? configureDetector : NULL
    };
    if (id >= FACES) {
        model.network = (const void *)(uintptr_t)files[id].net.address;
        model.io = (const void *)(uintptr_t)files[id].io.address;
        model.networkBytes = files[id].net.bytes;
        model.ioBytes = files[id].io.bytes;
    }
    engine.cached = TIDL_CACHED;
    engine.uncached = TIDL_UNCACHED;
    int32_t rc = networkOpen(&engine,&model,&ai->state);
    ai->cachedBytes = engine.cachedBytes;
    ai->uncachedBytes = engine.uncachedBytes;
    return rc;
}
static FrameStore *const frames = &MAILBOX->frames;
static struct {
    Tracker tracker;
    uint16_t history[48], samples, reps;
    Trail wrist;
    bool flexed;
    unsigned lastClass;
    float lastZ;
} session;

static void receive(uint16_t core, uint16_t client, uint32_t value, void *context)
{
    (void)client;
    (void)value;
    (void)context;
    if (core == CSL_CORE_ID_WKUP_R5FSS0_0) monitorWake();
    SemaphoreP_post(&wake);
}

static uint32_t elapsed(uint32_t start)
{
    return gtcToUsec(gtcLow()-start,hz);
}

static void fail(int32_t rc)
{
    ai->failedAt = ai->state;
    ai->error = rc;
    barrier();
    ai->state = AI_FAILED;
}

static bool publishMask(const uint8_t *labels, FrameInfo info, FrameHandle video)
{
    FrameInfo format = {AI_OUTPUT,AI_OUTPUT,AI_OUTPUT*4,ARGB8888,0,0};
    FrameHandle mask = frameBegin(frames,AI_IMAGE,format);
    if (!mask.generation) {
        ++ai->busy;
        return false;
    }
    VisionResult *result = &MAILBOX->result.results[mask.slot];
    result->scene = SEGMENTATION;
    if (!colorMask((uint32_t *)framePixels(mask),labels,result->maskCounts) ||
        !publishResult(MAILBOX,mask,video,info)) {
        frameCancel(frames,mask);
        fail(-104);
        return false;
    }
    return true;
}

static bool processPreview(unsigned scene, FrameHandle preview, uint32_t stamp, AiSample *sample)
{
    const float *out = networkOutput(&engine,0);
    VisionControls *controls = &MAILBOX->result.vision;
    VisionResult result = {.scene=scene};
    YoloOverlay overlay = {0};
    uint32_t *pixels = (uint32_t *)framePixels(preview);
    unsigned threshold = boxThreshold(MAILBOX);
    if (scene == DEPTH) {
        if (!drawDepth(pixels,out,&result,controls)) return false;
    } else if (scene == CLASSIFY) {
        if (!classify(out,result.rank)) return false;
        if (session.samples == 48) {
            memmove(session.history,session.history+1,47*sizeof(uint16_t));
            --session.samples;
        }
        session.history[session.samples++] = result.rank[0].score;
        memcpy(result.history,session.history,sizeof(session.history));
        result.samples = session.samples;
    } else if (scene == POSE || scene == POSE6D) {
        decodePose(out,&overlay,&result,controls);
        sample->detections = overlay.count;
        bool detected = visibleBoxes(&overlay,threshold) != 0;
        if (scene == POSE) {
            Joint *j = result.joints[0];
            unsigned angle = detected ? jointAngle(j[5],j[7],j[9]) : 0;
            Trail *path = &session.wrist;
            int dx = j[9].x-path->x[0], dy = j[9].y-path->y[0];
            if (!detected || j[9].score < 2500 || dx*dx+dy*dy > 240*240) {
                path->count = 0;
                session.flexed = false;
            }
            if (detected && j[9].score >= 2500) {
                if (path->count < TRAIL) ++path->count;
                for (unsigned i = path->count-1; i; --i) {
                    path->x[i] = path->x[i-1];
                    path->y[i] = path->y[i-1];
                }
                path->x[0] = j[9].x;
                path->y[0] = j[9].y;
            }
            result.wrist = *path;
            if (angle && angle < 65) session.flexed = true;
            if (angle > 145 && session.flexed) {
                session.flexed = false;
                ++session.reps;
            }
            result.elbow = angle;
            result.reps = session.reps;
        } else {
            float z = result.objects[0].translation[2];
            if (detected && session.lastZ > 0 && session.lastClass == overlay.boxes[0].category)
                result.jitter100 = fabsf(session.lastZ-z)*100;
            session.lastClass = overlay.boxes[0].category;
            session.lastZ = detected ? z : 0;
        }
    } else {
        sample->detections = decodeDetections(out,networkOutput(&engine,1),&overlay);
        if (scene == TRACKING)
            track(&session.tracker,&overlay,&result,threshold,controls->line,stamp,hz);
        if (scene == FACES && controls->pixelate) mosaic(pixels,&overlay,threshold);
    }
    MAILBOX->result.overlay[preview.slot] = overlay;
    MAILBOX->result.results[preview.slot] = result;
    return true;
}

static void infer(FrameHandle video, uint32_t previousId, unsigned scene)
{
    FrameInfo info = *frameInfo(frames,video);
    FrameHandle preview = {0};
    if (scene != SEGMENTATION) {
        FrameInfo format = {WIDTH/2,HEIGHT/2,WIDTH*2,ARGB8888,0,0};
        preview = frameBegin(frames,AI_IMAGE,format);
        if (!preview.generation) {
            ++ai->busy;
            frameRelease(frames,video,INFERENCE);
            return;
        }
    }
    uint32_t start = gtcLow();
    const uint8_t *src = frameRead(frames,video);
    bool ok = prepareVision(scene,networkInput(&engine),src,info);
    if (ok && preview.generation && scene != DEPTH)
        yoloPreview((uint32_t *)framePixels(preview),src,info.stride);
    bool pair = pairedScene(scene);
    if (!pair) frameRelease(frames,video,INFERENCE);
    if (!ok || MAILBOX->scene != scene) {
        if (pair) frameRelease(frames,video,INFERENCE);
        if (preview.generation) frameCancel(frames,preview);
        return;
    }
    uint32_t prep = elapsed(start);
    if (previousId && info.id-previousId < 0x80000000U && info.id != previousId)
        ai->skipped += info.id-previousId-1;

    ai->state = AI_PROCESS;
    start = gtcLow();
    int32_t rc = networkRun(&engine);
    uint32_t inference = elapsed(start);
    if (rc || MAILBOX->scene != scene) {
        if (pair) frameRelease(frames,video,INFERENCE);
        if (preview.generation) frameCancel(frames,preview);
        if (rc) fail(rc);
        return;
    }
    ai->state = AI_RUN;
    AiSample sample = {.id=info.id, .timestamp=info.timestamp, .prepUs=prep, .inferenceUs=inference};
    if (preview.generation) {
        if (!processPreview(scene,preview,info.timestamp,&sample) ||
            !publishResult(MAILBOX,preview,pair ? video : (FrameHandle){0},info)) {
            if (pair) frameRelease(frames,video,INFERENCE);
            frameCancel(frames,preview);
            fail(-106);
            return;
        }
    } else {
        if (!publishMask(networkOutput(&engine,0),info,video)) {
            frameRelease(frames,video,INFERENCE);
            return;
        }
        sample.checksum = maskChecksum(networkOutput(&engine,0));
    }
    uint32_t n = ai->count;
    AiSample prev = ai->sample[n&1];
    uint32_t now = gtcLow(), delta = now-prev.finished;
    uint32_t latency = gtcToUsec(now-info.timestamp,hz);
    sample.latencyUs = latency;
    sample.fps10 = previousId && delta ? 10ULL*hz/delta : 0;
    sample.prepTotal = prev.prepTotal+prep;
    sample.inferenceTotal = prev.inferenceTotal+inference;
    sample.latencyTotal = prev.latencyTotal+latency;
    sample.finished = now;
    ai->sample[(n+1)&1] = sample;
    barrier();
    ai->count = n+1;
}

static __attribute__((noinline)) bool loadReference(unsigned id)
{
    if (id == SEGMENTATION) {
        prepareBars(networkInput(&engine));
        return true;
    }
    uintptr_t address = MODEL_ELEPHANT_ADDR;
    size_t bytes = MODEL_ELEPHANT_BYTES;
    if (id != YOLO) {
        address = files[id].reference.address;
        bytes = files[id].reference.bytes;
    }
    if (!bytes || bytes > engine.input.bytes) return false;
    memcpy(networkInput(&engine),(const void *)address,bytes);
    return true;
}

static void benchmark(uint32_t ticket, unsigned scene)
{
    unsigned id = modelId(scene);
    uint32_t total = 0, matches = 0;
    ai->state = AI_PROCESS;
    for (unsigned i = 0; i <= AI_TRIALS; ++i) {
        ai->benchUs = 10*i+1;
        if (!loadReference(id)) { fail(-108); return; }
        ai->benchUs = 10*i+2;
        uint32_t start = gtcLow();
        int32_t rc = networkRun(&engine);
        if (rc) {
            fail(rc);
            return;
        }
        if (i) {
            total += elapsed(start);
            ai->benchUs = 10*i+3;
            if (id >= FACES) {
                if (referenceMatch(id,networkOutput(&engine,0))) ++matches;
            } else if (id == YOLO) {
                YoloOverlay result;
                decodeDetections(networkOutput(&engine,0),networkOutput(&engine,1),&result);
                if (visibleBoxes(&result,DEFAULT_BOX_PERCENT) == 1 && elephantMatch(result.boxes))
                    ++matches;
            } else {
                ai->checksum = maskChecksum(networkOutput(&engine,0));
                if (ai->checksum == AI_BAR_CHECKSUM) ++matches;
            }
        }
        yieldToMonitor();
    }
    ai->benchUs = total;
    ai->matches = matches;
    barrier();
    ai->benchDone = ticket;
}

static void worker(void *arg)
{
    (void)arg;
    hz = gtcFrequency();
    if (MAILBOX->abi != PLATFORM_ABI || !hz || SemaphoreP_constructBinary(&wake,0) != SystemP_SUCCESS || !startMonitor() ||
        IpcNotify_registerClient(AI_CLIENT,receive,NULL) != SystemP_SUCCESS) {
        fail(-105);
        vTaskDelete(NULL);
        return;
    }
    ai->state = AI_IDLE;
    uint32_t generation = 0, previous = 0;
    for (;;) {
        retireSources(MAILBOX);
        uint32_t ticket = ai->benchRequest;
        bool bench = ticket != ai->benchDone;
        unsigned scene = MAILBOX->scene;
        if ((!bench && !inferenceScene(scene)) || ai->state == AI_FAILED) {
            frameUnpublish(frames,AI_IMAGE);
            retireSources(MAILBOX);
            /* A rejected descriptor or insufficient arena space belongs
             * to one network. Leave other demos accessible after ai stop. */
            if (ai->state == AI_FAILED && !inferenceScene(scene) &&
                (ai->failedAt == AI_MODEL || ai->failedAt == AI_ALLOC)) {
                ai->model = 0;
                ai->benchDone = ticket;
                ai->error = 0;
                ai->state = AI_IDLE;
            } else if (ai->state != AI_FAILED) ai->state = AI_IDLE;
            generation = previous = 0;
        } else {
            if (bench && !inferenceScene(scene)) scene = SEGMENTATION;
            if (ai->model != scene) {
                bool reuse = engine.outputCount && modelId(ai->model) == modelId(scene);
                frameUnpublish(frames,AI_IMAGE);
                retireSources(MAILBOX);
                generation = previous = 0;
                ai->count = ai->busy = ai->skipped = 0;
                memset(ai->sample,0,sizeof(ai->sample));
                barrier();
                ai->model = scene;
                if (scene != SEGMENTATION && scene != DEPTH && !checkPreview()) {
                    fail(-107);
                    continue;
                }
                uint32_t start = gtcLow();
                /* Tracking and detection use the same weights and tensors.
                 * A presentation change only resets the tracking session. */
                int32_t rc = reuse ? 0 : selectModel(scene);
                if (rc) {
                    fail(rc);
                    continue;
                }
                ai->initUs = reuse ? 0 : elapsed(start);
            }
            if (bench) {
                benchmark(ticket,scene);
                previous = 0;
                continue;
            }
            ai->state = AI_RUN;
            if (MAILBOX->result.vision.frozen && generation) {
                SemaphoreP_pend(&wake,pdMS_TO_TICKS(100));
                continue;
            }
            if (!generation) memset(&session,0,sizeof(session));
            FrameHandle h = frameAcquireLatest(frames,VIDEO,INFERENCE);
            if (h.generation && h.generation != generation) {
                uint32_t id = frameInfo(frames,h)->id;
                generation = h.generation;
                infer(h,previous,scene);
                previous = id;
                yieldToMonitor();
                continue;
            }
            if (h.generation) frameRelease(frames,h,INFERENCE);
        }
        /* A full IPC FIFO can lose a notification. Always resample DDR. */
        SemaphoreP_pend(&wake,pdMS_TO_TICKS(100));
    }
}

int main(void)
{
    static StackType_t stack[128*1024/sizeof(StackType_t)] __attribute__((aligned(8192)));
    static StaticTask_t task;
    System_init();
    Board_init();
    TaskHandle_t handle = xTaskCreateStatic(worker,"inference",sizeof(stack)/sizeof(stack[0]),
                                            NULL,4,stack,&task);
    configASSERT(handle);
    vTaskStartScheduler();
    return 1;
}
