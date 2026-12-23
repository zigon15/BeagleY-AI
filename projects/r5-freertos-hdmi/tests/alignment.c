#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "pairing.h"
#include "render.h"
#include "scenes.h"
#include "video.h"
#include "vision_ops.h"

static Mailbox box;
static Renderer renderer;
static Graphics graphics;
static PlaneLoans display;
static Surface buffers[5];

static bool pin(unsigned slot, FrameHandle h)
{
    assert(box.frames.bank[VIDEO].slots[h.slot].refs[SUBMISSION]);
    return planeBind(&display,&box.frames,slot,h);
}

static bool submit(void *arg, const Batch *batch)
{
    return renderBatch(arg,batch);
}

static FrameHandle capture(unsigned id)
{
    FrameHandle h = frameBegin(&box.frames,VIDEO,videoFormat);
    assert(h.generation && framePublish(&box.frames,h,id,100*id));
    return frameAcquireLatest(&box.frames,VIDEO,INFERENCE);
}

static FrameHandle result(unsigned scene, FrameHandle src)
{
    FrameInfo rgb = {WIDTH/2,HEIGHT/2,WIDTH*2,ARGB8888,0,0};
    FrameInfo map = {AI_OUTPUT,AI_OUTPUT,AI_OUTPUT*4,ARGB8888,0,0};
    FrameInfo format = scene == SEGMENTATION ? map : rgb;
    FrameHandle h = frameBegin(&box.frames,AI_IMAGE,format);
    assert(h.generation);
    uint32_t *pixels = (void *)framePixels(h);
    for (unsigned i = 0; i < frameBytes(format)/4; ++i)
        pixels[i] = 0xff000000U | i;
    box.result.results[h.slot] = (VisionResult){.scene=scene};
    box.result.overlay[h.slot] = (YoloOverlay){0};
    assert(publishResult(&box,h,src,*frameInfo(&box.frames,src)));
    return h;
}

static void draw(unsigned scene, bool changed, bool full, unsigned slot)
{
    planeRelease(&display,&box.frames,slot);
    renderer.back = slot;
    renderer.sample = (FrameSample){0};
    box.scene = scene;
    box.result.vision.fullscreen = full;
    gfxBegin(&graphics,submit,&renderer);
    assert(drawScene(&graphics,&box,scene,changed,0,(SceneClock){0}));
    assert(gfxPresent(&graphics));
    if (!full) {
        const FrameInfo *shown = frameInfo(&box.frames,display.slot[slot]);
        assert(renderer.sample.paired && shown && shown->id == renderer.sample.imageId);
        assert(shown->timestamp == renderer.sample.captureTime);
    } else assert(!display.slot[slot].generation);
}

static void checkMask(unsigned slot, bool full)
{
    unsigned w = full ? WIDTH : WIDTH/2, h = full ? HEIGHT : HEIGHT/2;
    unsigned top = HEIGHT-h;
    for (unsigned y = 0; y < h-(full ? 0 : 36); ++y) {
        for (unsigned x = 0; x < w; ++x) {
            unsigned sx = (2*x+1)*AI_OUTPUT/(2*w), sy = (2*y+1)*AI_OUTPUT/(2*h);
            assert(buffers[slot][(top+y)*WIDTH+x] == (0xff000000U | (sy*AI_OUTPUT+sx)));
        }
    }
}

static void pairedFrames(void)
{
    FrameHandle first = capture(7);
    FrameHandle mask = result(SEGMENTATION,first);
    FrameHandle held = frameAcquireLatest(&box.frames,AI_IMAGE,APPLICATION);
    assert(held.generation == mask.generation);
    /* Camera has advanced by two frames. All three targets must still use 7. */
    FrameHandle newer = capture(8);
    assert(frameRelease(&box.frames,newer,INFERENCE));
    FrameHandle next = capture(9);
    for (unsigned i = 0; i < 3; ++i) {
        draw(SEGMENTATION,i==0,false,i);
        checkMask(i,false);
        assert(frameInfo(&box.frames,display.slot[i])->id == 7);
    }
    result(SEGMENTATION,next);
    assert(box.source[held.slot].generation == first.generation);
    frameRelease(&box.frames,held,APPLICATION);
    retireSources(&box);
    assert(!box.source[held.slot].generation);
    FrameSlot *slot = &box.frames.bank[VIDEO].slots[first.slot];
    assert(!slot->refs[INFERENCE] && slot->refs[DISPLAY_READER] == 3);
    for (unsigned i = 0; i < 6; ++i) {
        draw(SEGMENTATION,false,true,i%3);
        checkMask(i%3,true);
    }
    assert(!slot->refs[DISPLAY_READER]);
    /* A grid must not remain in the tile cache after it is removed. */
    box.grid = 1;
    draw(SEGMENTATION,false,false,1);
    assert(buffers[1][WIDTH/4+WIDTH*(HEIGHT*3/4)] == 0xffffcc44);
    box.grid = 0;
    for (unsigned i = 0; i < 3; ++i) {
        draw(SEGMENTATION,false,false,i);
        checkMask(i,false);
    }
}

static void poseGeometry(void)
{
    ImageTransform t = visionTransform(POSE6D);
    assert(t.activeWidth == 640 && t.activeHeight == 360 && t.top == 0 && t.left == 0);
    assert(imageSourceX(t,320) == WIDTH/2 && imageSourceY(t,180) == HEIGHT/2);
    assert(imagePanel(-10,WIDTH,WIDTH/2) == -5);
    FrameHandle h = result(POSE6D,capture(10));
    static float rows[YOLO_ROWS][15];
    float *v = rows[0];
    v[0] = 200; v[1] = 80; v[2] = 440; v[3] = 320;
    v[4] = 0.95f; v[5] = 1;
    v[6] = 1; v[9] = 0.05f; v[10] = 1;
    v[12] = (320-312.987f)*1000/1066.778f;
    v[13] = (180-241.311f)*1000/1067.487f;
    v[14] = 1000;
    memcpy(rows[1],v,sizeof(rows[1]));
    rows[1][1] = 361; rows[1][3] = 450; /* Entirely inside bottom padding. */
    VisionResult *r = &box.result.results[h.slot];
    YoloOverlay *o = &box.result.overlay[h.slot];
    decodePose(v,o,r,&box.result.vision);
    assert(o->count == 1 && o->boxes[0].top == 240 && o->boxes[0].bottom == 960);
    const ObjectPose *obj = &r->objects[0];
    assert(fabsf(obj->rotation[3]) < 0.00001f);
    assert(abs(obj->points[8][0]-WIDTH/2) <= 1 && abs(obj->points[8][1]-HEIGHT/2) <= 1);
    for (unsigned i = 0; i < 3; ++i) {
        draw(POSE6D,i==0,false,i);
        /* The X axis starts at panel center, in the lower panel only. */
        unsigned x = obj->points[8][0]/2+10, y = obj->points[8][1]/2;
        assert(buffers[i][(HEIGHT/2+y)*WIDTH+x] == 0xffff5050);
        assert(!buffers[i][y*WIDTH+x]);
    }
    draw(POSE6D,false,true,1);
    assert(buffers[1][obj->points[8][1]*WIDTH+obj->points[8][0]+20] == 0xffff5050);
    for (unsigned i = 0; i < 3; ++i) planeRelease(&display,&box.frames,i);
    frameUnpublish(&box.frames,AI_IMAGE);
    retireSources(&box);
    for (unsigned i = 0; i < VIDEO_SLOTS; ++i)
        for (unsigned j = 0; j < READER_COUNT; ++j)
            assert(!box.frames.bank[VIDEO].slots[i].refs[j]);
}

int main(void)
{
    renderInit(&renderer,buffers[0],buffers[1],buffers[2],buffers[3],buffers[4]);
    renderer.frames = &box.frames;
    renderer.bindCapture = pin;
    pairedFrames();
    poseGeometry();
    puts("@INFO Paired capture retirement, mask grid, fullscreen and 6D registration passed\r");
}
