#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <string.h>
#include "scenes.h"
#include "render.h"
#include "pattern.h"
#include "color.h"
#include "cpu.h"

static Mailbox box;
static Surface a,b,c,background,offscreen;
static Renderer r;
static Graphics g;
static unsigned caches;
static const FrameInfo nv12 = {WIDTH,HEIGHT,WIDTH,NV12,0,0};

static uint32_t timer(void)
{
    static uint32_t ticks = UINT32_MAX-24;
    return ++ticks;
}

static void statistics(void)
{
    static RgbHistory rgb;
    FrameStore *pool = &box.frames;
    FrameSample profile = {0};
    SceneClock clock = {30000,timer,&profile};
    assert(!rgbUpdate(&rgb,pool,clock));
    /* A nontrivial pitch catches incorrect UV addressing. */
    FrameInfo padded = nv12;
    padded.stride = WIDTH+128;
    FrameHandle h = frameBegin(pool,VIDEO,padded);
    uint8_t *p = framePixels(h);
    memset(p,0x55,frameBytes(padded));
    for (unsigned y = 0; y < HEIGHT*3/2; ++y)
        memset(p+y*padded.stride,y < HEIGHT ? 81 : 128,WIDTH);
    p += HEIGHT*padded.stride;
    for (unsigned y = 0; y < HEIGHT/2; ++y)
        for (unsigned x = 0; x < WIDTH; x += 2) {
            p[y*padded.stride+x] = 90;
            p[y*padded.stride+x+1] = 240;
        }
    assert(framePublishCpu(pool,h,1,UINT32_MAX-499));
    assert(rgbUpdate(&rgb,pool,clock) && rgb.count == 1 && rgb.id == 1);
    assert(rgb.bins[0][255] == RGB_SAMPLES && rgb.bins[1][0] == RGB_SAMPLES &&
           rgb.bins[2][0] == RGB_SAMPLES);
    assert(rgb.means[0][0] == 255 && !rgb.means[1][0] && !rgb.means[2][0]);
    assert(profile.ticks[RGB_CONVERT] && profile.ticks[RGB_BINS]);
    profile = (FrameSample){0};
    assert(!rgbUpdate(&rgb,pool,clock) && rgb.count == 1);
    assert(!profile.ticks[RGB_CONVERT] && !profile.ticks[RGB_BINS]);
    assert(!pool->bank[VIDEO].slots[h.slot].refs[APPLICATION]);
    /* Cross low-word wrap, then roll past both the time and storage limits. */
    for (unsigned i = 1; i <= 340; ++i) {
        h = frameBegin(pool,VIDEO,nv12);
        if (i <= 2) nv12Pattern(framePixels(h),false);
        assert(framePublishCpu(pool,h,i+1,i*1000-500));
        assert(rgbUpdate(&rgb,pool,clock));
        assert(rgb.count == (i < 300 ? i+1 : 301));
        assert(fabsf(rgb.seconds[0]+(rgb.count-1)/30.0f) < 0.00001f);
        assert(rgb.seconds[rgb.count-1] == 0);
        for (unsigned ch = 0; ch < 3; ++ch) {
            unsigned n = 0;
            for (unsigned k = 0; k < 256; ++k) n += rgb.bins[ch][k];
            assert(n == RGB_SAMPLES && fabsf(rgb.means[ch][rgb.count-1]-127.5f) < 0.2f);
        }
    }
    h = frameBegin(pool,VIDEO,nv12);
    assert(framePublishCpu(pool,h,400,800000) && rgbUpdate(&rgb,pool,clock));
    assert(rgb.count == 1);
    frameUnpublish(pool,VIDEO);
}

static void cpuStatistics(void)
{
    CpuCounters prev = {UINT32_MAX-99999,300000,5000,7000};
    CpuCounters now = {prev.total+200000,480000,19000,11000};
    CpuSample s;
    assert(!cpuDelta(prev,prev,&s) && !cpuDelta(now,prev,&s));
    assert(cpuDelta(prev,now,&s) && s.timeUs == 100000 && s.elapsed == 200000);
    CpuHistory h;
    CpuFeed feed = {.sequence=UINT32_MAX-1};
    cpuPublish(&feed,s);
    cpuStart(&h,&feed);
    assert(!cpuUpdate(&h,&feed) && !h.count && isnan(h.seconds[0]));
    s.timeUs -= s.elapsed;
    cpuPublish(&feed,s);
    assert(!feed.sequence && cpuUpdate(&h,&feed) && !cpuUpdate(&h,&feed));
    assert(h.count == 1 && isnan(h.seconds[1]) && h.limit == 20);
    assert(h.percent[CPU_MAIN][0] == 7 && h.percent[CPU_AUX][0] == 2);
    assert(h.percent[CPU_SYSTEM][0] == 1 && h.percent[CPU_BUSY][0] == 10);
    for (unsigned i = 1; i <= 55; ++i) {
        s.timeUs += s.elapsed;
        s.idle = 183000;
        s.main = 12000;
        cpuPublish(&feed,s);
        assert(cpuUpdate(&h,&feed) && h.limit == 20);
        assert(h.count == (i < 50 ? i+1 : 51));
        assert(fabsf(h.seconds[0]+(h.count-1)*0.2f) < 1e-5f);
    }
    s.timeUs += 245000;
    s.idle = 0;
    s.main = 200001;
    cpuPublish(&feed,s);
    assert(cpuUpdate(&h,&feed) && h.limit == 100 && h.count == 50);
    assert(h.percent[CPU_MAIN][49] == 100 && h.percent[CPU_BUSY][49] == 100);
    assert(!h.percent[CPU_SYSTEM][49] && !h.percent[CPU_AUX][49]);
    assert(fabsf(h.seconds[48]+0.245f) < 1e-5f);
    s.timeUs += 11000000;
    s.idle = 200001;
    cpuPublish(&feed,s);
    assert(cpuUpdate(&h,&feed) && h.limit == 1 && h.count == 1);
    assert(isnan(h.seconds[1]) && !h.percent[CPU_BUSY][0]);
}

static bool submit(void *context, const Batch *batch)
{
    (void)context;
    for (unsigned i = 0; i < batch->commands; ++i)
        caches += batch->cmd[i].op == CACHE;
    return renderBatch(&r,batch);
}

/* Composite a synthetic camera image for host inspection. The board uses
 * the DSS scaler; nearest-neighbour here is sufficient to verify layout. */
static void preview(const char *path, const uint8_t *p)
{
    FILE *file = fopen(path,"wb");
    assert(file);
    fprintf(file,"P6\n%d %d\n255\n",WIDTH,HEIGHT);
    Canvas v = r.video;
    assert(!v.x && !v.y && v.w == 960 && v.h == 540);
    unsigned traces[CPU_CORES][CPU_TRACES] = {0};
    const uint32_t colors[] = {0x5ce0bd,0xff9f43,0xc19bff,0x00d4ff};
    for (int y = 0; y < HEIGHT; ++y)
        for (int x = 0; x < WIDTH; ++x) {
            uint32_t rgb = r.buffers[r.back].pixels[y*WIDTH+x];
            if (x < v.w && y >= v.y && y < v.y+v.h) {
                assert(!rgb);
                unsigned u = x*WIDTH/v.w, t = (y-v.y)*HEIGHT/v.h;
                const uint8_t *uv = p+(HEIGHT+t/2)*WIDTH+(u&~1U);
                rgb = yuvToRgb(p[t*WIDTH+u],uv[0],uv[1]);
            } else {
                assert(rgb>>24 == 255);
                if (x < 960 && y >= 612 && (y-612)%234 >= 42)
                    for (unsigned j = 0; j < CPU_TRACES; ++j)
                        traces[(y-612)/234][j] += (rgb&0xffffff) == colors[j];
            }
            fputc(rgb>>16,file);
            fputc(rgb>>8,file);
            fputc(rgb,file);
        }
    assert(!ferror(file) && !fclose(file));
    for (unsigned core = 0; core < CPU_CORES; ++core)
        for (unsigned j = 0; j < CPU_TRACES; ++j)
            assert(traces[core][j] > 100);
}

int main(int argc, char **argv)
{
    assert(argc == 2);
    statistics();
    cpuStatistics();
    renderInit(&r,a,b,c,background,offscreen);
    r.frames = &box.frames;
    box.camera.settings = cameraDefaults(false);
    box.camera.fps10 = 300;
    box.camera.fitPhase = FIT_TRACK;
    for (unsigned i = 0; i <= 300; ++i) {
        FrameHandle h = frameBegin(&box.frames,VIDEO,nv12);
        uint8_t *p = framePixels(h);
        if (i < 2) {
            for (unsigned y = 0; y < HEIGHT; ++y)
                for (unsigned x = 0; x < WIDTH; ++x)
                    p[y*WIDTH+x] = 40+x*105/WIDTH+y*55/HEIGHT;
        }
        for (unsigned y = 0; y < HEIGHT/2; ++y)
            for (unsigned x = 0; x < WIDTH; x += 2) {
                unsigned k = (HEIGHT+y)*WIDTH+x;
                p[k] = 90+(int)(35*sin(i*0.05))+x*60/WIDTH;
                p[k+1] = 115+(int)(32*cos(i*0.08))+y*80/HEIGHT;
            }
        assert(framePublishCpu(&box.frames,h,i+1,i*1000));
        if (i && i%6 == 0) {
            uint32_t t = i/6*200000;
            unsigned plot = 11500+3000*sin(i*0.08), cli = i%60 ? 180 : 3100;
            unsigned render = 97000+16000*cos(i*0.07), camera = 11500+3200*sin(i*0.12);
            cpuPublish(&box.cpu[CPU_WKUP],(CpuSample){t,200000,199000-plot-cli,plot,cli});
            cpuPublish(&box.cpu[CPU_MCU],(CpuSample){t,200000,197000-render-camera,render,camera});
        }
        r.back = i%3;
        gfxBegin(&g,submit,NULL);
        assert(drawScene(&g,&box,DASHBOARD,!i,0,(SceneClock){.hz=30000}) && gfxPresent(&g));
        assert(!box.frames.bank[VIDEO].slots[h.slot].refs[APPLICATION]);
        if (!i) assert(!r.color[0] && r.color[960/SPAN_PIXELS] == 0xff000000U);
        if (i == 300) {
            preview(argv[1],p);
            caches = 0;
            unsigned last = r.back;
            r.back = (i+1)%3;
            gfxBegin(&g,submit,NULL);
            assert(drawScene(&g,&box,DASHBOARD,false,0,(SceneClock){.hz=30000}) && gfxPresent(&g));
            assert(!caches && !memcmp(r.buffers[last].pixels,r.buffers[r.back].pixels,sizeof(Surface)));
        }
    }
    puts("@INFO RGB sampling, dual-core CPU histories, dashboard layout and repeated refresh passed\r");
}
