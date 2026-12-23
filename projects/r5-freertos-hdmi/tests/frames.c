#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "scenes.h"
#include "render.h"
#include "video.h"
#include "imx219.h"
#include "camera.h"
#include "pattern.h"

static Mailbox box;
static FrameStore *const store = &box.frames;
static Surface a,b,c,bg,off;
static Renderer r;
static Graphics g;
static uint8_t registers[65536];
static unsigned writes, fail;

static bool sensor(uint16_t reg, uint8_t value)
{
    if (++writes == fail) return false;
    registers[reg] = value;
    return true;
}

static unsigned pair(unsigned reg)
{
    return registers[reg]*256+registers[reg+1];
}

static void sensorTest(void)
{
    assert(sensorConfigure(sensor,true,10000,2*GAIN_ONE));
    assert(!registers[0x100] && registers[0x114] == 1 && pair(0x18c) == 0x0a0a);
    assert(pair(0x166)-pair(0x164)+1 == WIDTH && pair(0x16c) == WIDTH);
    assert(pair(0x16a)-pair(0x168)+1 == HEIGHT && pair(0x16e) == HEIGHT);
    assert(pair(0x160) == 1763 && pair(0x162) == 3448);
    assert(pair(0x15a) == 529 && registers[0x157] == 128 && pair(0x600) == 2);
    assert(!sensorExposure(sensor,0) && !sensorGain(sensor,11*GAIN_ONE));
    unsigned count = writes;
    for (fail = 1; fail <= count; ++fail) {
        writes = 0;
        assert(!sensorConfigure(sensor,false,10000,GAIN_ONE) && writes == fail);
    }
}

static FrameHandle publish(unsigned bank, FrameInfo f, unsigned id)
{
    FrameHandle h = frameBegin(store,bank,f);
    assert(h.generation && !frameInfo(store,h));
    assert(framePublish(store,h,id,id*100));
    assert(!framePublish(store,h,id,0) && !frameCancel(store,h));
    return h;
}

static void ownership(void)
{
    FrameInfo f = {WIDTH,HEIGHT,WIDTH,NV12,0,0};
    VideoPlane v = {0};
    assert(!frameAcquireLatest(store,VIDEO,INFERENCE).generation);
    assert(!frameBegin(store,VIDEO,(FrameInfo){WIDTH,HEIGHT,WIDTH*4,XRGB8888,0,0}).generation);
    assert(!frameBytes((FrameInfo){65534,65534,65534,NV12,0,0}));
    assert(!frameBytes((FrameInfo){5,4,10,YUYV,0,0}));
    assert(!frameBytes((FrameInfo){6,5,6,NV12,0,0}));
    assert(!frameBytes((FrameInfo){4,4,7,RGB565,0,0}));
    store->bank[VIDEO].sequence = UINT32_MAX-(VIDEO_SLOTS-1);
    FrameHandle first = publish(VIDEO,f,1);
    assert(videoArm(&v,store,true,true) && videoVsync(&v,store,false));
    FrameHandle ml = frameAcquireLatest(store,VIDEO,INFERENCE);
    assert(ml.generation == first.generation && framePixels(ml) == framePixels(v.front));
    assert(frameRetain(store,ml,INFERENCE));
    assert(frameRelease(store,ml,INFERENCE));
    FrameHandle second = publish(VIDEO,f,2);
    assert(videoArm(&v,store,true,false));
    FrameHandle third = publish(VIDEO,f,3);
    FrameHandle app = frameAcquireLatest(store,VIDEO,APPLICATION);
    assert(app.generation == third.generation);
    FrameHandle fourth = publish(VIDEO,f,4);
    FrameHandle extra[VIDEO_SLOTS];
    for (unsigned i = 4; i < VIDEO_SLOTS; ++i) {
        extra[i] = frameBegin(store,VIDEO,f);
        assert(extra[i].generation);
    }
    assert(!videoVsync(&v,store,true) && !videoArm(&v,store,true,true));
    assert(!frameBegin(store,VIDEO,f).generation);
    assert(videoVsync(&v,store,false) && v.front.generation == second.generation);
    assert(!frameBegin(store,VIDEO,f).generation); /* slow ML still owns first */
    assert(frameInfo(store,ml)->id == 1 && frameInfo(store,ml)->timestamp == 100);
    assert(frameRelease(store,ml,INFERENCE) && !frameRelease(store,ml,INFERENCE));
    FrameHandle next = frameBegin(store,VIDEO,f);
    assert(next.slot == ml.slot && !frameInfo(store,ml) && !frameRetain(store,ml,APPLICATION));
    assert(frameCancel(store,next) && !frameCancel(store,next));
    for (unsigned i = 4; i < VIDEO_SLOTS; ++i) assert(frameCancel(store,extra[i]));
    assert(videoArm(&v,store,true,false) && videoVsync(&v,store,false));
    assert(v.front.generation == fourth.generation); /* skip superseded third */
    assert(!videoArm(&v,store,true,false));
    assert(videoArm(&v,store,true,true) && !videoVsync(&v,store,false));
    assert(frameRelease(store,app,APPLICATION));
    frameUnpublish(store,VIDEO);
    assert(videoArm(&v,store,false,true));
    assert(!videoVsync(&v,store,true) && v.front.generation);
    videoReset(&v,store);
    for (unsigned i = 0; i < VIDEO_SLOTS; ++i)
        for (unsigned j = 0; j < READER_COUNT; ++j)
            assert(!store->bank[VIDEO].slots[i].refs[j]);
}

static bool submit(void *ctx, const Batch *batch)
{
    return renderBatch(ctx,batch);
}

static void diagnosticSamples(void)
{
    FrameStore s = {0};
    BarSamples samples;
    sampleBars(&s,&samples);
    assert(!samples.haveRaw && !samples.haveVideo);
    FrameHandle raw = frameBegin(&s,RAW_CAPTURE,rawFormat);
    FrameHandle nv = frameBegin(&s,VIDEO,videoFormat);
    assert(raw.generation && nv.generation);
    uint8_t *p = framePixels(raw);
    for (unsigned i = 0; i < BAR_COUNT; ++i) {
        unsigned x = i*BAR_WIDTH+BAR_WIDTH/2;
        for (unsigned j = 0; j < 4; ++j) {
            unsigned n = (HEIGHT/2+j/2)*rawFormat.stride+2*(x+j%2);
            p[n] = 4*i+j;
            p[n+1] = 3;
        }
    }
    nv12Pattern(framePixels(nv),false);
    assert(framePublishCpu(&s,raw,23,0) && framePublishCpu(&s,nv,22,0));
    assert(!frameReadRange(&s,raw,UINT32_MAX,2));
    assert(!frameReadRange(&s,raw,1,UINT32_MAX));
    assert(!frameReadRange(&s,nv,frameBytes(videoFormat)-1,2));
    assert(!frameReadRange(&s,nv,0,0));
    sampleBars(&s,&samples);
    assert(samples.haveRaw && samples.haveVideo);
    assert(samples.rawId == 23 && samples.videoId == 22 && samples.generation == nv.generation);
    for (unsigned i = 0; i < BAR_COUNT; ++i)
        for (unsigned j = 0; j < 4; ++j)
            assert(samples.bayer[i][j] == 768+4*i+j);
    assert(!memcmp(samples.yuv[5],(uint8_t[]){81,90,240},3));
    assert(!memcmp(samples.yuv[7],(uint8_t[]){16,128,128},3));
    assert(!s.bank[RAW_CAPTURE].slots[raw.slot].refs[DIAGNOSTIC]);
    assert(!s.bank[VIDEO].slots[nv.slot].refs[DIAGNOSTIC]);
}

static int32_t convert(FrameHandle input, FrameHandle output)
{
    assert(input.bank == RAW_CAPTURE && output.bank == VIDEO);
    const FrameInfo *f = frameInfo(store,input);
    assert(f && store->bank[RAW_CAPTURE].slots[input.slot].refs[PROCESSOR]);
    assert(!frameInfo(store,output)); /* invisible to readers during DMA */
    framePixels(output)[0] = (uint8_t)f->id;
    return 0;
}

static int32_t timeout(FrameHandle input, FrameHandle output)
{
    convert(input,output);
    return -42;
}

static void pipeline(void)
{
    VideoPlane v = {0};
    FrameHandle held = {0};
    for (unsigned i = 1; i <= 120; ++i) {
        publish(RAW_CAPTURE,rawFormat,i);
        assert(!processLatest(store,&box.camera,convert));
        assert(videoArm(&v,store,true,false));
        assert(!videoVsync(&v,store,true));
        assert(videoVsync(&v,store,false));
        assert(frameInfo(store,v.front)->timestamp == i*100);
        if (i%3 == 1) {
            if (held.generation) assert(frameRelease(store,held,INFERENCE));
            held = frameAcquireLatest(store,VIDEO,INFERENCE);
            assert(framePixels(held) == framePixels(v.front));
        }
        assert(*frameRead(store,held) == i-(i-1)%3);
        assert(!videoArm(&v,store,true,false)); /* repeated HDMI refresh */
    }
    assert(frameRelease(store,held,INFERENCE));
    videoReset(&v,store);
    FrameHandle readers[VIDEO_SLOTS];
    for (unsigned i = 0; i < VIDEO_SLOTS; ++i) {
        publish(RAW_CAPTURE,rawFormat,121+i);
        assert(!processLatest(store,&box.camera,convert));
        readers[i] = frameAcquireLatest(store,VIDEO,INFERENCE);
    }
    assert(!box.camera.skipped);
    publish(RAW_CAPTURE,rawFormat,125);
    assert(!processLatest(store,&box.camera,convert) && box.camera.skipped == 1);
    for (unsigned i = 0; i < VIDEO_SLOTS; ++i)
        assert(frameRelease(store,readers[i],INFERENCE));
    uint32_t before = store->bank[VIDEO].latest;
    assert(processLatest(store,&box.camera,timeout) == -42);
    assert(store->bank[VIDEO].latest == before);
    unsigned writing = 0, reading = 0;
    for (unsigned i = 0; i < VIDEO_SLOTS; ++i) {
        writing += store->bank[VIDEO].slots[i].writing;
        reading += store->bank[RAW_CAPTURE].slots[i].refs[PROCESSOR];
    }
    assert(writing == 1 && reading == 1);
}

static void pixels(unsigned format, unsigned stride, const uint8_t *bytes, uint32_t color)
{
    FrameInfo f = {2,2,stride,format,0,0};
    FrameHandle h = frameBegin(store,ASSETS,f);
    assert(h.generation);
    memcpy(framePixels(h),bytes,frameBytes(f));
    assert(framePublish(store,h,1,0));
    h = frameAcquireLatest(store,ASSETS,APPLICATION);
    gfxBegin(&g,submit,&r);
    ImageDraw d = {h,{0,0,2,2},{0,0,2,2},0,255};
    assert(gfxDrawFrame(&g,gfxCanvas(10,10,2,2),store,d));
    assert(frameRelease(store,h,APPLICATION));
    assert(store->bank[ASSETS].slots[h.slot].refs[SUBMISSION] == 1);
    assert(gfxPresent(&g));
    assert(!store->bank[ASSETS].slots[h.slot].refs[SUBMISSION]);
    assert(b[10*WIDTH+10] == color);
    gfxBegin(&g,submit,&r);
    assert(gfxPresent(&g) && !b[10*WIDTH+10]);
}

static void raster(void)
{
    renderInit(&r,a,b,c,bg,off);
    r.frames = store;
    pixels(XRGB8888,8,(uint8_t[16]){3,2,1},0x010203);
    pixels(ARGB8888,8,(uint8_t[16]){0,0,255,128},0x7f0000);
    pixels(RGB565,4,(uint8_t[8]){0xe0,7},0x00ff00);
    pixels(GRAY8,2,(uint8_t[4]){50},0x323232);
    pixels(NV12,2,(uint8_t[6]){235,16,16,16,128,128},0xffffff);
    pixels(YUYV,4,(uint8_t[8]){81,90,16,240},0xff0000);
    pixels(RGGB8,2,(uint8_t[4]){128},0x808080);
    pixels(RGGB10,4,(uint8_t[8]){255,3},0xffffff);
    FrameInfo f = {3,2,4,GRAY8,0,0};
    FrameHandle h = frameBegin(store,ASSETS,f);
    memcpy(framePixels(h),(uint8_t[]){1,2,3,99,4,5,6,99},8);
    assert(framePublish(store,h,42,0));
    h = frameAcquireLatest(store,ASSETS,APPLICATION);
    ImageDraw d = {h,{1,0,2,2},{-1,0,4,4},FLIP_X|FLIP_Y,255};
    gfxBegin(&g,submit,&r);
    assert(gfxDrawFrame(&g,gfxCanvas(1,1,3,4),store,d));
    assert(gfxPresent(&g));
    assert(b[WIDTH+1] == 0x060606 && b[WIDTH+2] == 0x050505 && b[4*WIDTH+3] == 0x020202);
    assert(!b[WIDTH] && !b[WIDTH+4]);
    gfxBegin(&g,submit,&r);
    assert(gfxDrawFrame(&g,gfxOffscreen(0,0,8,8),store,d));
    g.batch.cmd[0].image.frame.slot = 99;
    assert(!renderBatch(&r,&g.batch));
    g.batch.cmd[0].image = d;
    gfxAbort(&g);
    assert(!store->bank[ASSETS].slots[h.slot].refs[SUBMISSION]);
    assert(frameRelease(store,h,APPLICATION));
    SceneClock clock = {.hz=1000000};
    for (unsigned scene = IMAGES; scene <= RAW_VIEW; ++scene) {
        gfxBegin(&g,submit,&r);
        assert(drawScene(&g,&box,scene,true,512,clock) && gfxPresent(&g));
        if (scene == PREVIEW) {
            assert(r.video.w && !b[0]);
            assert((b[r.video.h/2*WIDTH+r.video.w/2]>>24) == 255);
        } else if (scene == DASHBOARD) {
            assert(!r.video.x && !r.video.y && r.video.w == 960 && r.video.h == 540);
            assert(!b[539*WIDTH+959] && b[540*WIDTH] == 0xff000000U);
            assert(!b[0] && b[960] == 0xff000000U);
        }
    }
    /* Switching from a camera view to RGB must disable the video layer.
     * Check the cached repeat as well as the initial draw. */
    box.camera.state = CAMERA_PATTERN;
    gfxBegin(&g,submit,&r);
    assert(drawScene(&g,&box,PREVIEW,true,0,clock) && gfxPresent(&g));
    assert(r.video.w == WIDTH && !b[HEIGHT/2*WIDTH+WIDTH/2]);
    for (unsigned i = 0; i < 2; ++i) {
        r.back = i+1;
        gfxBegin(&g,submit,&r);
        assert(drawScene(&g,&box,RGB_BARS,!i,0,clock) && gfxPresent(&g));
        assert(!r.video.w);
        for (unsigned x = 0; x < WIDTH; ++x)
            assert(r.buffers[r.back].pixels[HEIGHT/2*WIDTH+x] == rgbBar(x/BAR_WIDTH));
    }
}

int main(void)
{
    sensorTest();
    diagnosticSamples();
    ownership();
    pipeline();
    raster();
    puts("@INFO IMX219 configuration, shared frames, delayed DMA releases and image formats passed\r");
}
