#include <assert.h>
#include <stdio.h>
#include "scenes.h"
#include "render.h"
#include "vision_ops.h"
#include "model_files.h"

static Renderer renderer;
static Surface buffers[5];
static Graphics graphics;
static Mailbox box;
static float tensor[3*640*640];
static uint8_t video[WIDTH*HEIGHT*3/2];

static bool submit(void *ctx, const Batch *batch)
{
    return renderBatch(ctx,batch);
}

static void testInputs(void)
{
    FrameInfo frame = {WIDTH,HEIGHT,WIDTH,NV12,0,0};
    memset(video,81,WIDTH*HEIGHT);
    for (unsigned i = WIDTH*HEIGHT; i < sizeof(video); i += 2) {
        video[i] = 90;
        video[i+1] = 240;
    }
    for (unsigned scene = FACES; scene < SCENE_COUNT; ++scene) {
        const VisionModel *m = visionModel(scene);
        unsigned plane = m->width*m->height;
        unsigned bytes = plane*3*(m->floatInput ? 4 : 1);
        uint8_t *p = (uint8_t *)tensor;
        memset(p,0x55,sizeof(tensor));
        assert(prepareVision(scene,tensor,video,frame));
        if (bytes < sizeof(tensor)) assert(p[bytes] == 0x55);
        if (scene == DEPTH) assert(tensor[0] == 1 && !tensor[plane*2]);
        else if (m->floatInput) {
            assert(tensor[0] == 0 && tensor[2*plane] == 255);
            assert(tensor[360*640] == 114 && tensor[3*plane-1] == 114);
        } else assert(p[0] == 0 && p[2*plane] == 255);
        if (scene != TRACKING) assert(files[scene].reference.bytes == bytes);
    }
    /* Compare every streamed output element with the scalar transform,
     * including odd chroma sites, crop offsets, normalization and padding. */
    for (unsigned i = 0; i < sizeof(video); ++i) video[i] = (i*17u+(i>>9)*13u)&255;
    for (unsigned scene = SEGMENTATION; scene < SCENE_COUNT; ++scene) {
        const VisionModel *m = visionModel(scene);
        unsigned w = m->width, h = m->height, plane = w*h;
        unsigned used = w == 416 ? 234 : w == 640 ? 360 : h;
        unsigned sw = scene == CLASSIFY ? 945 : WIDTH, sh = scene == CLASSIFY ? 945 : HEIGHT;
        assert(prepareVision(scene,tensor,video,frame));
        for (unsigned y = 0; y < h; ++y)
            for (unsigned x = 0; x < w; ++x) {
                uint32_t rgb = 0x727272;
                if (y < used) {
                    unsigned sx = (WIDTH-sw)/2+(2*x+1)*sw/(2*w);
                    unsigned sy = (HEIGHT-sh)/2+(2*y+1)*sh/(2*used);
                    const uint8_t *uv = video+WIDTH*(HEIGHT+sy/2)+(sx&~1u);
                    rgb = yuvToRgb(video[sy*WIDTH+sx],uv[0],uv[1]);
                }
                for (unsigned c = 0; c < 3; ++c) {
                    unsigned i = c*plane+y*w+x;
                    unsigned ch = scene == DEPTH || scene == SEGMENTATION ? 2-c : c;
                    uint8_t value = rgb>>(ch*8);
                    if (m->floatInput)
                        assert(tensor[i] == (scene == DEPTH ? value*(1.0f/255.0f) : (float)value));
                    else assert(((uint8_t *)tensor)[i] == value);
                }
            }
    }
    assert(!prepareVision(SCENE_COUNT,tensor,video,frame));
    frame.width = 1280;
    assert(!prepareVision(POSE,tensor,video,frame));
    memset(tensor,0,sizeof(tensor));
    Prediction rank[TOP_CLASSES];
    assert(classify(tensor,rank) && rank[9].id == 9 && rank[9].score == 10);
    tensor[42] = 10000;
    assert(classify(tensor,rank) && rank[0].id == 42 && rank[0].score == FULL_SCORE);
    tensor[0] = NAN;
    assert(!classify(tensor,rank));
}

static void testTracker(void)
{
    Tracker tracker = {0};
    VisionResult r = {0};
    uint32_t start = UINT32_MAX-80000;
    for (unsigned i = 0; i < 20; ++i) {
        int x = i < 10 ? 850+20*i : 1050-20*(i-10);
        YoloOverlay o = {.count=1,.boxes={{x-50,200,x+50,380,0,7500}}};
        if (i == 3) o.count = 0;
        track(&tracker,&o,&r,50,50,start+i*40000,1000000);
        assert(r.trails[0].id == 1);
    }
    assert(r.left == 1 && r.right == 1);
    assert(r.trails[0].count == TRAIL && r.trails[0].vx < 0 && r.trails[0].ageMs == 760);
    YoloOverlay o = {.count=1,.boxes={{800,200,900,380,2,9000}}};
    track(&tracker,&o,&r,50,50,start+800000,1000000);
    assert(r.trails[0].id == 2);
    track(&tracker,&o,&r,50,25,start+840000,1000000);
    assert(r.line == 480 && !r.left && !r.right);
    assert(jointAngle((Joint){10,0,5000},(Joint){0,0,5000},(Joint){0,10,5000}) == 90);
}

static void renderResult(unsigned scene, FrameHandle h)
{
    box.scene = box.ai.model = scene;
    box.ai.state = AI_RUN;
    box.ai.count = 1;
    for (unsigned i = 0; i < 5; ++i) {
        box.result.vision.fullscreen = i == 2 || i == 3;
        box.result.vision.hide = i == 3;
        renderer.back = i%3;
        gfxBegin(&graphics,submit,&renderer);
        assert(drawScene(&graphics,&box,scene,i == 0,200*i,(SceneClock){0}));
        assert(gfxPresent(&graphics));
        assert(renderer.sample.imageId == 100+scene);
        const FrameSlot *slot = &box.frames.bank[AI_IMAGE].slots[h.slot];
        assert(!slot->refs[APPLICATION] && !slot->refs[SUBMISSION]);
        const uint32_t *pixels = renderer.buffers[renderer.back].pixels;
        if (box.result.vision.fullscreen) assert(pixels[10*WIDTH+10] >> 24 == 255);
        else assert(!pixels[10*WIDTH+10] && pixels[800*WIDTH+500] >> 24 == 255);
    }
    frameUnpublish(&box.frames,AI_IMAGE);
}

static void exercise(unsigned scene, const char *name, const char *work)
{
    char path[1024];
    snprintf(path,sizeof(path),"%s/%s",work,name);
    const VisionModel *m = visionModel(scene);
    unsigned elements = m->outWidth*m->outHeight+(m->twoOutputs ? YOLO_ROWS : 0);
    FILE *file = fopen(path,"rb");
    assert(file && fread(tensor,sizeof(float),elements,file) == elements && fgetc(file) == EOF);
    fclose(file);
    if (scene != TRACKING) assert(referenceMatch(scene,tensor));
    FrameHandle h = frameBegin(&box.frames,AI_IMAGE,(FrameInfo){WIDTH/2,HEIGHT/2,WIDTH*2,ARGB8888,0,0});
    assert(h.generation);
    uint32_t *pixels = (uint32_t *)framePixels(h);
    for (unsigned i = 0; i < WIDTH*HEIGHT/4; ++i) pixels[i] = 0xff000000 | i;
    VisionResult *v = &box.result.results[h.slot];
    *v = (VisionResult){.scene=scene};
    YoloOverlay *o = &box.result.overlay[h.slot];
    *o = (YoloOverlay){0};
    if (scene == CLASSIFY) {
        assert(classify(tensor,v->rank) && v->rank[0].id == 386);
        assert(!strcmp(predictionName(scene,386),"African elephant"));
        v->samples = 2;
        v->history[1] = v->rank[0].score;
    } else if (scene == POSE || scene == POSE6D) {
        decodePose(tensor,o,v,&box.result.vision);
        assert(o->count && o->count <= MAX_PEOPLE);
        if (scene == POSE) assert(v->joints[0][0].score > 5000);
        else {
            assert(o->boxes[0].category == 1 && v->objects[0].translation[2] > 1100);
            ObjectPose calibrated;
            VisionControls lens = {.fx=550,.fy=550,.cx=320,.cy=180};
            assert(projectObject(&calibrated,tensor+6,1,&lens));
            assert(calibrated.translation[2] > 590 && calibrated.translation[2] < 620);
            tensor[14] = NAN;
            assert(!projectObject(&calibrated,tensor+6,1,&lens));
        }
    } else if (scene == DEPTH) {
        assert(drawDepth(pixels,tensor,v,&box.result.vision));
        assert(v->near100 < v->center100 && v->center100 < v->far100);
        tensor[1] = NAN;
        assert(!drawDepth(pixels,tensor,v,&box.result.vision));
    } else {
        assert(decodeDetections(tensor,tensor+1000,o));
        if (scene == FACES) {
            assert(visibleBoxes(o,30) == 2);
            unsigned k = o->boxes[0].top/2*(WIDTH/2)+o->boxes[0].left/2;
            assert(pixels[k] != pixels[k+1]);
            mosaic(pixels,o,30);
            assert(pixels[k] == pixels[k+1]);
        } else {
            Tracker t = {0};
            track(&t,o,v,50,50,1,1000000);
            assert(v->trails[0].id);
        }
    }
    assert(framePublishCpu(&box.frames,h,100+scene,1234));
    renderResult(scene,h);
    printf("@INFO %s: reference output, dashboard, fullscreen and frame release passed\r\n",m->title);
}

int main(int argc, char **argv)
{
    assert(argc == 2);
    testInputs();
    testTracker();
    renderInit(&renderer,buffers[0],buffers[1],buffers[2],buffers[3],buffers[4]);
    renderer.frames = &box.frames;
    exercise(FACES,"faces/target.bin",argv[1]);
    exercise(CLASSIFY,"classify/target.bin",argv[1]);
    exercise(POSE,"pose/target.bin",argv[1]);
    exercise(TRACKING,"detections.bin",argv[1]);
    exercise(DEPTH,"depth/target.bin",argv[1]);
    exercise(POSE6D,"pose6d/target.bin",argv[1]);
}
