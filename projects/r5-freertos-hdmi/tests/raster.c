#define _POSIX_C_SOURCE 200809L
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "demo.h"
#include "render.h"

void referenceInit(Renderer *, Surface, Surface, Surface, Surface, Surface);
bool referenceBatch(Renderer *, const Batch *);

static Renderer r, ref;
static Surface pixels[5], golden[5], difference;
static Graphics g;
static unsigned worst;
static uint64_t changed;
static bool compare;

static uint32_t nanos(void)
{
    struct timespec t;
    assert(!clock_gettime(CLOCK_MONOTONIC,&t));
    return (uint32_t)(t.tv_sec*1000000000ULL+t.tv_nsec);
}

static bool submit(void *ctx, const Batch *b)
{
    (void)ctx;
    if (compare) assert(referenceBatch(&ref,b));
    uint32_t start = nanos();
    assert(renderBatch(&r,b));
    r.sample.ticks[RENDER_TIME] += nanos()-start;
    return true;
}

static void checkPixels(unsigned tolerance)
{
    uint32_t *a = pixels[r.back], *b = golden[r.back];
    if (!memcmp(a,b,sizeof(Surface))) return;
    for (unsigned n = 0; n < WIDTH*HEIGHT; ++n) {
        if (a[n] == b[n]) continue;
        ++changed;
        unsigned delta = 0;
        for (int bit = 0; bit < 24; bit += 8) {
            int v = (a[n] >> bit) & 255, w = (b[n] >> bit) & 255;
            unsigned d = abs(v-w);
            if (d > delta) delta = d;
        }
        if (delta > worst) worst = delta;
        if (delta > tolerance) {
            fprintf(stderr,"(%u,%u): %08x vs %08x, delta %u\n",
                    n%WIDTH,n/WIDTH,a[n],b[n],delta);
            abort();
        }
        if (delta > difference[n]) difference[n] = delta;
    }
}

static void init(bool check)
{
    compare = check;
    renderInit(&r,pixels[0],pixels[1],pixels[2],pixels[3],pixels[4]);
    if (check) referenceInit(&ref,golden[0],golden[1],golden[2],golden[3],golden[4]);
    r.timer = nanos;
}

static void begin(bool diagnostics)
{
    r.sample = (FrameSample){.ticket=1,.diagnostics=diagnostics};
    gfxBegin(&g,submit,NULL);
}

static void finish(unsigned tolerance, unsigned stride)
{
    assert(gfxPresent(&g) && !r.open);
    if (compare) checkPixels(tolerance);
    ref.back = r.back = (r.back+stride)%SCANOUT_BUFFERS;
}

static void backgrounds(void)
{
    init(true);
    Canvas c = gfxCanvas(0,0,WIDTH,HEIGHT);
    const uint32_t colors[] = {0,0xffffff,0x182230,0x765432};
    begin(true);
    for (unsigned i = 0; i < 4; ++i)
        assert(gfxClear(&g,gfxCanvas(i*480,0,480,HEIGHT),colors[i]));
    Canvas gradient = gfxOffscreen(50,50,256,64);
    for (int x = 0; x < 256; ++x)
        assert(gfxLine(&g,gradient,(Point){x,0},(Point){x,63},x*0x010101,1));
    assert(gfxBlit(&g,gfxCanvas(397,19,513,101),gradient));
    assert(gfxText(&g,c,(Point){300,590},"white / dark / RGB",FONT40,CENTER,0x20459a));
    assert(gfxCache(&g,c));
    finish(0,1);
    for (unsigned i = 0; i < 16; ++i) {
        begin(true);
        if (i == 5 || i == 10) {
            /* Both ends share spans with existing background content. */
            Canvas panel = gfxCanvas(467,47,29,241);
            assert(gfxClear(&g,panel,i == 5 ? 0xcc8844 : 0));
            assert(gfxCache(&g,panel));
        }
        if (i < 12) {
            for (int w = 1; w <= 8; ++w) {
                int y = w*7+i*3;
                assert(gfxLine(&g,c,(Point){1930,y},(Point){-6,y},0xd0ff31,w));
                assert(gfxLine(&g,c,(Point){475+w,y},(Point){475+w,500},0xff0280,w));
            }
        }
        finish(0,i%4 == 0 ? 2 : 1);
        assert(!memcmp(pixels[3],golden[3],sizeof(Surface)));
        const uint32_t *v = r.stats.value;
        assert(v[DIRTY_SPANS] == v[BLACK_SPANS]+v[SOLID_SPANS]+v[MIXED_SPANS]);
        if (i == 8)
            assert(v[BLACK_SPANS] && v[SOLID_SPANS] && v[MIXED_SPANS] && v[BG_READ] < v[FB_WRITE]);
    }
}

static void slopes(void)
{
    init(true);
    for (int width = 1; width <= 8; ++width) {
        begin(false);
        for (int i = 0; i < 32; ++i) {
            Canvas c = gfxCanvas((i%8)*240,(i/8)*260,240,260);
            int dy = (i*31+width*3)%240;
            Point p = {-5,8}, q = {230,8+dy};
            if (i & 1) p.y = 254, q.y = 254-dy;
            if (i & 2) {
                p = (Point){p.y,p.x};
                q = (Point){q.y,q.x};
            }
            assert(gfxLine(&g,c,i & 4 ? q : p,i & 4 ? p : q,0xffffff,width));
        }
        finish(4,1);
    }
    begin(true);
    assert(gfxLine(&g,gfxCanvas(5,9,500,400),(Point){INT16_MIN,INT16_MIN},
                   (Point){INT16_MAX,INT16_MAX},0xffffff,8));
    finish(4,1);
    assert(r.stats.value[CLIPPED] > 0);
}

static void dashboard(bool check)
{
    init(check);
    assert(demoInit(gfxCanvas(0,0,WIDTH,HEIGHT)));
    Profile p = {0};
    for (unsigned i = 0; i < WARMUP_FRAMES+PROFILE_FRAMES; ++i) {
        begin(false);
        assert(demoGenerate(i*1000/60) && demoDraw(&g));
        finish(5,check && i%7 == 0 ? 2 : 1);
        if (i >= WARMUP_FRAMES) assert(profileRender(&p,&r.sample,NULL));
    }
    if (!check) {
        TimeRange total = profileRange(&p,RENDER_TIME);
        printf("-{I} cached     %8u %8u %8u %8u %8u\r\n",
               profileRange(&p,RESTORE).average/1000,profileRange(&p,STROKES).average/1000,
               total.average/1000,total.p95/1000,total.p99/1000);
    }
}

int main(int argc, char **argv)
{
    assert(argc == 2);
    backgrounds();
    slopes();
    dashboard(true);
    FILE *diff = fopen(argv[1],"wb");
    assert(diff);
    fprintf(diff,"P5\n%d %d\n255\n",WIDTH,HEIGHT);
    for (unsigned i = 0; i < WIDTH*HEIGHT; ++i) fputc(difference[i]*48,diff);
    assert(!ferror(diff) && !fclose(diff));
    printf("@INFO Reference comparison: %llu changed pixels across all frames, max channel delta %u/255\r\n",
           (unsigned long long)changed,worst);
    /* Keep memory traffic from the reference and comparison out of timing. */
    puts("@INFO Host renderBatch times (120 frames, microseconds, no DSS or cache clean):\r");
    puts("-{I} Renderer    Restore    Lines     Mean      P95      P99\r");
    dashboard(false);
    puts("-COMPLETE\r\n\r");
    return 0;
}
