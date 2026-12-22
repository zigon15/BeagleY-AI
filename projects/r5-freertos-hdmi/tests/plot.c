#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <string.h>
#include "demo.h"
#include "render.h"

static Surface front, back, third, bg, scratch, refFront, refBack, refThird, refBg, refScratch;
static Renderer renderer, reference;
static Graphics graphics;
static unsigned batches, commands, points, caches, flips;
static uint32_t *image;

static uint32_t testClock(void)
{
    static uint32_t tick;
    return ++tick;
}

static bool submit(void *arg, const Batch *b)
{
    (void)arg;
    assert(!flips);
    assert((batches == 0) == !!(b->flags & BEGIN_FRAME));
    assert(b->commands <= MAX_COMMANDS && b->points <= MAX_POINTS);
    for (unsigned i = 0; i < b->commands; ++i)
        caches += b->cmd[i].op == CACHE;
    ++batches;
    commands += b->commands;
    points += b->points;
    assert(renderBatch(&renderer,b));
    /* Compare incremental span restoration with a full copy every frame. */
    reference.buffers[reference.back].initialized = false;
    assert(renderBatch(&reference,b));
    if (b->flags & END_FRAME) {
        image = renderer.buffers[renderer.back].pixels;
        assert(!memcmp(image,reference.buffers[reference.back].pixels,sizeof(Surface)));
        renderer.back = (renderer.back+1) % SCANOUT_BUFFERS;
        reference.back = renderer.back;
        ++flips;
    }
    return true;
}

static void reset(void)
{
    renderInit(&renderer,front,back,third,bg,scratch);
    renderInit(&reference,refFront,refBack,refThird,refBg,refScratch);
}

static void begin(void)
{
    batches = commands = points = caches = flips = 0;
    gfxBegin(&graphics,submit,NULL);
}

static void finish(void)
{
    assert(gfxPresent(&graphics) && flips == 1 && !renderer.open);
    assert(!gfxPresent(&graphics));
}

static void preview(const char *path)
{
    FILE *file = fopen(path,"wb");
    assert(file);
    fprintf(file,"P6\n%d %d\n255\n",WIDTH,HEIGHT);
    for (int i = 0; i < WIDTH*HEIGHT; ++i) {
        fputc(image[i] >> 16,file);
        fputc(image[i] >> 8,file);
        fputc(image[i],file);
    }
    assert(!ferror(file) && !fclose(file));
}

static void dashboard(const char *path)
{
    reset();
    assert(demoInit(gfxCanvas(0,0,WIDTH,HEIGHT)));
    renderer.timer = testClock;
    for (unsigned i = 0; i <= 120; ++i) {
        renderer.sample = (FrameSample){0};
        begin();
        assert(demoGenerate(i * 1000/60) && demoDraw(&graphics));
        finish();
        assert(renderer.sample.ticks[RESTORE] == 1 && renderer.sample.ticks[STROKES] > 0);
        if (i == 0) {
            assert(batches > 1 && commands > MAX_COMMANDS);
            assert(renderer.sample.ticks[GLYPHS] && renderer.sample.ticks[RECTANGLES]);
            preview(path);
        } else {
            assert(!caches && !renderer.sample.ticks[GLYPHS] && !renderer.sample.ticks[RECTANGLES]);
        }
        /* Reuse the superseded buffer out of order as in mailbox mode. */
        if (i % 7 == 0)
            renderer.back = reference.back = (renderer.back+1) % SCANOUT_BUFFERS;
    }
}

static void clipping(void)
{
    reset();
    Canvas c = gfxCanvas(53,71,63,53);
    assert(!gfxValidCanvas(gfxCanvas(-1,0,40,40)));
    assert(!gfxValidCanvas(gfxCanvas(WIDTH-1,0,2,1)));
    begin();
    assert(gfxLine(&graphics,c,(Point){INT16_MIN,0},(Point){INT16_MAX,0},0xffffff,8));
    assert(gfxLine(&graphics,c,(Point){62,100},(Point){62,-100},0xff00ff,5));
    assert(gfxText(&graphics,c,(Point){4,51},"Wide",FONT40,CENTER,0xff0000));
    assert(gfxText(&graphics,c,(Point){2,8},"Y axis",FONT26,VERTICAL,0xaaaaaa));
    finish();
    assert(image[71*WIDTH+53] == 0xffffff);
    assert(image[123*WIDTH+115] == 0xff00ff);
    for (int i = 0; i < WIDTH*HEIGHT; ++i)
        if (i%WIDTH < 53 || i%WIDTH > 115 || i/WIDTH < 71 || i/WIDTH > 123)
            assert(!image[i]);

    begin();
    Canvas src = gfxOffscreen(70,10,2,2);
    assert(gfxClear(&graphics,src,0x112233));
    assert(gfxLine(&graphics,src,(Point){0,0},(Point){1,0},0x445566,1));
    assert(gfxBlit(&graphics,gfxCanvas(20,40,10,8),src));
    assert(!gfxBlit(&graphics,src,c));
    finish();
    assert(image[43*WIDTH+29] == 0x445566 && image[44*WIDTH+20] == 0x112233);
    assert(!image[43*WIDTH+30] && !image[10*WIDTH+70]);
}

static void layout(void)
{
    reset();
    Figure fig = plotFigure(gfxCanvas(123,37,1280,960));
    assert(!plotSubplot(&fig,2,2,0) && !plotSubplot(&fig,2,2,5));
    assert(!plotAxesRect(&fig,0.4f,0,0.7f,1));
    Axes *a = plotAxesRect(&fig,0,0,1,0.6f);
    Axes *b = plotAxesRect(&fig,0,0.6f,0.5f,0.4f);
    Axes *d = plotAxesRect(&fig,0.5f,0.6f,0.5f,0.4f);
    Axes *right = plotTwinY(&fig,a);
    assert(a && b && d && right && !plotTwinY(&fig,a));
    float y[] = {-1.83f,3.26f,0};
    float x[] = {1,10,100}, y2[] = {1000,1250,1500}, flat[] = {2,2,2};
    assert(plotLine(a,NULL,y,3,0x00ffff,"Left"));
    assert(plotLine(right,x,y2,3,0xff8800,"Right"));
    assert(plotLine(b,NULL,flat,3,0xff0000,NULL));
    assert(plotLine(d,x,x,3,0x00ff00,NULL));
    assert(plotXLog(d,true) && plotYLog(d,true));
    assert(!plotYLim(d,0,10) && !plotXLim(d,NAN,1));
    plotHysteresis(a,true);
    begin();
    assert(plotRender(&graphics,&fig));
    finish();
    assert(a->x.max >= 100 && a->y.min <= y[0] && a->y.max >= y[1] && a->y.max < 10);
    assert(right->y.min >= 900 && right->y.max >= 1500);
    assert(right->plot.x == a->plot.x && right->plot.h == a->plot.h);
    assert(b->y.min < 2 && b->y.max > 2);
    assert(a->plot.w > b->plot.w && a->plot.y+a->plot.h < b->plot.y);
    Canvas log = d->plot;
    assert(image[(log.y+log.h/2)*WIDTH+log.x+log.w/2] != 0);
    float ymax = a->y.max;
    y[1] = 3;
    begin();
    assert(plotRender(&graphics,&fig));
    finish();
    assert(!caches && a->y.max == ymax);
    y[1] = 12;
    begin();
    assert(plotRender(&graphics,&fig));
    finish();
    assert(caches == 1 && a->y.max >= 12);
    assert(plotResize(&fig,gfxCanvas(10,20,320,180)));
    begin();
    assert(plotRender(&graphics,&fig));
    finish();
    assert(b->plot.w == 160 && b->plot.h == 72);
    for (int i = 0; i < WIDTH*HEIGHT; ++i)
        if (i%WIDTH < 10 || i%WIDTH >= 330 || i/WIDTH < 20 || i/WIDTH >= 200)
            assert(!image[i]);
    assert(plotResize(&fig,gfxOffscreen(42,0,640,400)));
    begin();
    assert(plotRender(&graphics,&fig));
    assert(gfxBlit(&graphics,gfxCanvas(20,20,640,400),fig.canvas));
    finish();
    assert(!memcmp(image+20*WIDTH+20,scratch+42,640*sizeof(uint32_t)));
    assert(image[(a->plot.y+20)*WIDTH+a->plot.x-42+20] != 0);
}

static void dense(void)
{
    reset();
    static float y[100000];
    y[50000] = 1;
    y[50001] = -1;
    Figure fig = plotFigure(gfxCanvas(0,0,100,51));
    Axes *a = plotSubplot(&fig,1,1,1);
    assert(plotLine(a,NULL,y,100000,0xffdd00,NULL));
    begin();
    assert(plotRender(&graphics,&fig));
    finish();
    assert(points <= 200);
    assert(image[50] == 0xffdd00 && image[50*WIDTH+50] == 0xffdd00);
    float gap[] = {0,0,NAN,0,0};
    assert(plotSetData(a,0,NULL,gap,5) && !plotSetData(a,1,NULL,gap,5));
    begin();
    assert(plotRender(&graphics,&fig));
    finish();
    assert(image[25*WIDTH+5] && !image[25*WIDTH+50] && image[25*WIDTH+95]);

    static Point many[MAX_POINTS*2+1];
    for (unsigned i = 0; i < sizeof(many)/sizeof(*many); ++i)
        many[i] = (Point){i%100,1};
    begin();
    assert(gfxPolyline(&graphics,fig.canvas,many,sizeof(many)/sizeof(*many),0xffffff,1));
    finish();
    assert(batches == 3 && points == MAX_POINTS*2+3);
}

static void separateFigures(void)
{
    reset();
    Figure left = plotFigure(gfxCanvas(15,10,480,270));
    Figure right = plotFigure(gfxCanvas(495,10,480,270));
    Axes *a = plotSubplot(&left,1,1,1);
    Axes *b = plotSubplot(&right,1,1,1);
    plotBackground(a,0x182230);
    plotBackground(b,0xffffff);
    float y[] = {-1,1};
    assert(plotLine(a,NULL,y,2,0x00ff00,NULL));
    assert(plotLine(b,NULL,y,2,0x0000ff,NULL));
    for (int i = 0; i < 4; ++i) {
        if (i == 1)
            assert(plotResize(&left,gfxCanvas(29,20,200,120)));
        begin();
        assert(plotRender(&graphics,&left) && plotRender(&graphics,&right));
        finish();
        assert(image[a->plot.y*WIDTH+a->plot.x+a->plot.w-1] == 0x00ff00);
        assert(image[b->plot.y*WIDTH+b->plot.x+b->plot.w-1] == 0x0000ff);
        assert(image[left.canvas.y*WIDTH+left.canvas.x] == 0x182230);
        assert(image[right.canvas.y*WIDTH+right.canvas.x] == 0xffffff);
        if (i)
            assert(!image[10*WIDTH+15] && !image[145*WIDTH+255]);
        if (i >= 2)
            assert(!caches);
    }
}

static void histograms(void)
{
    reset();
    Figure fig = plotFigure(gfxCanvas(20,10,81,51));
    Axes *a = plotSubplot(&fig,1,1,1);
    float samples[] = {-2,-1,0,0.99f,1,1.5f,2,3,4,5,NAN,INFINITY};
    uint32_t bins[4], second[4] = {0,0,0,0};
    assert(!plotHistogramBins(a,second,0,0,4,1,NULL));
    assert(!plotHistogramBins(a,second,4,4,4,1,NULL));
    assert(!plotHistogramBins(a,second,4,NAN,4,1,NULL));
    assert(!plotHistogram(a,NULL,1,bins,4,0,4,1,NULL));
    assert(plotHistogram(a,samples,12,bins,4,0,4,0xff0000,"Raw"));
    assert(!plotXLog(a,true));
    assert(plotHistogramBins(a,second,4,0,4,0x00ff00,"Counts"));
    assert(!plotSetData(a,1,NULL,samples,3) && !plotSetData(a,0,samples,samples,3));
    assert(!plotHistogramStyle(a,0,PLOT_LINE) && !plotHistogramStyle(a,2,PLOT_BARS));
    assert(plotHistogramStyle(a,1,PLOT_STEP));
    plotHysteresis(a,true);
    begin();
    assert(plotRender(&graphics,&fig));
    finish();
    assert(!memcmp(bins,(uint32_t[]){2,2,1,2},sizeof(bins)));
    assert(a->x.min == 0 && a->x.max == 4 && a->y.min == 0 && a->y.max == 2);
    assert(image[10*WIDTH+20] == 0xff0000 && image[10*WIDTH+100] == 0xff0000);
    assert(!image[10*WIDTH+70] && image[35*WIDTH+70] == 0xff0000);
    assert(!image[20*WIDTH+19] && !image[20*WIDTH+101]);
    second[2] = 5;
    assert(plotSetData(a,0,NULL,NULL,0));
    begin();
    assert(plotRender(&graphics,&fig));
    finish();
    assert(caches == 1 && a->y.max == 5 && !bins[0] && !bins[3]);
    assert(image[10*WIDTH+70] == 0x00ff00 && !image[30*WIDTH+70]);
    second[2] = 4;
    begin();
    assert(plotRender(&graphics,&fig));
    finish();
    assert(!caches && a->y.max == 5 && !image[10*WIDTH+70]);
    assert(image[20*WIDTH+70] == 0x00ff00);
    /* Manual axes must still re-bin incoming data and clip both ends. */
    assert(plotXLim(a,1,3) && plotYLim(a,0,1));
    assert(plotSetData(a,0,NULL,samples+4,1));
    second[2] = 0;
    begin();
    assert(plotRender(&graphics,&fig));
    finish();
    assert(bins[1] == 1 && image[10*WIDTH+30] == 0xff0000);
    assert(!image[10*WIDTH+19] && !image[10*WIDTH+101]);

    static uint32_t many[4097];
    for (unsigned i = 0; i < 4097; ++i) many[i] = i%2 ? 10 : 100;
    fig = plotFigure(gfxOffscreen(17,3,300,130));
    a = plotSubplot(&fig,1,1,1);
    assert(plotXLog(a,true) && plotYLog(a,true));
    assert(!plotHistogramBins(a,bins,4,0,4,1,NULL));
    assert(plotHistogramBins(a,many,4097,1,1000,0xb4cc55,"Many"));
    assert(plotHistogramStyle(a,0,PLOT_STEP));
    begin();
    assert(plotRender(&graphics,&fig));
    finish();
    assert(a->x.min > 0 && a->y.min > 0 && a->y.max >= 100 && batches >= 2);
}

static void invalid(void)
{
    reset();
    Batch b = {.commands=1,.points=2,.flags=BEGIN_FRAME | END_FRAME};
    b.cmd[0] = (Command){.canvas=gfxCanvas(0,0,40,40),.op=LINE,.count=2,.size=1,.first=1};
    assert(!renderBatch(&renderer,&b));
    b.cmd[0].first = 0;
    b.cmd[0].canvas.x = WIDTH;
    assert(!renderBatch(&renderer,&b));
    b.cmd[0] = (Command){.canvas=gfxCanvas(0,0,40,40),.op=TEXT,.count=1};
    memset(b.cmd[0].text,'A',sizeof(b.cmd[0].text));
    assert(!renderBatch(&renderer,&b));
    b.commands = 0;
    b.flags = END_FRAME;
    assert(!renderBatch(&renderer,&b));
    b.flags = BEGIN_FRAME;
    assert(renderBatch(&renderer,&b) && !renderBatch(&renderer,&b));
}

int main(int argc, char **argv)
{
    assert(argc == 2);
    dashboard(argv[1]);
    clipping();
    layout();
    dense();
    separateFigures();
    histograms();
    invalid();
    puts("@INFO Plot tests passed: 121 animation frames, histograms, clipping, layout, scaling, batching and validation\r");
    return 0;
}
