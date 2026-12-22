#include "scenes.h"
#include "cpu.h"
#include "pattern.h"
#include "plot.h"
#include <math.h>
#include <string.h>
#if defined(BUILD_WKUP_R5)
#include <kernel/nortos/dpl/common/printf.h>
#else
#include <stdio.h>
#endif

static FrameHandle gradient;

static bool images(Graphics *g, FrameStore *frames, Canvas screen, bool changed, uint32_t ms)
{
    if (!frameInfo(frames,gradient)) {
        FrameInfo f = {320,180,640,RGB565,0,0};
        FrameHandle h = frameBegin(frames,ASSETS,f);
        if (!h.generation) return false;
        uint16_t *p = (uint16_t *)framePixels(h);
        for (unsigned y = 0; y < f.height; ++y)
            for (unsigned x = 0; x < f.width; ++x)
                *p++ = ((x/10)<<11) | ((y*63/179)<<5) | ((x/20 ^ y/20)&1 ? 31 : 8);
        if (!framePublishCpu(frames,h,1,0)) return false;
        gradient = frameAcquireLatest(frames,ASSETS,APPLICATION);
    }
    if (changed) {
        ImageDraw picture = {gradient,{0,0,320,180},{160,90,1600,900},FIT,255};
        if (!gfxClear(g,screen,0x111820) || !gfxDrawFrame(g,screen,frames,picture) ||
            !gfxCache(g,screen)) return false;
    }
    ImageDraw tile = {gradient,{80,45,160,90},{(int)(ms/3%2200)-280,450,320,180},FLIP_X,180};
    return gfxDrawFrame(g,screen,frames,tile);
}

static bool diagnostic(Graphics *g, FrameStore *frames, Canvas screen)
{
    FrameHandle h = frameAcquireLatest(frames,RAW_CAPTURE,APPLICATION);
    if (!h.generation) return true;
    /* Average neither the pixels nor the channels. A 4:1 preview samples
     * the same Bayer site throughout and doesn't need an ISP. */
    ImageDraw d = {h,{0,0,WIDTH,HEIGHT},{720,405,480,270},0,255};
    bool ok = gfxDrawFrame(g,screen,frames,d);
    frameRelease(frames,h,APPLICATION);
    return ok;
}

enum { VIEW_WIDTH = WIDTH/2, VIEW_HEIGHT = HEIGHT/2, STRIP = 72,
       CPU_HEIGHT = (HEIGHT-VIEW_HEIGHT-STRIP)/CPU_CORES,
       INK = 0xffffff, LABEL = 0xbac0c8 };
static const uint32_t colors[] = {0xff6066,0x4de391,0x579dff};
static const char *const names[] = {"R","G","B"};
static const uint32_t cpuColors[] = {0x5ce0bd,0xff9f43,0xc19bff,0x00d4ff};
static Figure charts;
static RgbHistory history;
static CpuHistory load[CPU_CORES];
static Axes *cpuAxes[CPU_CORES];

static bool initDashboard(const Mailbox *box, Canvas screen)
{
    memset(&history,0,sizeof(history));
    history.seconds[0] = history.seconds[1] = NAN;
    charts = plotFigure(screen);
    Axes *mean = plotSubplot(&charts,2,2,2);
    Axes *hist = plotSubplot(&charts,2,2,4);
    if (!mean || !hist || !plotXLim(mean,-RGB_SECONDS,0) || !plotYLim(mean,0,255) ||
        !plotXLim(hist,0,255)) return false;
    plotTitle(mean,"RGB average");
    plotXLabel(mean,"Time (s)");
    plotYLabel(mean,"Intensity");
    plotTitle(hist,"RGB histogram");
    plotXLabel(hist,"Intensity (0-255)");
    plotYLabel(hist,"Samples");
    plotHysteresis(hist,true);
    for (unsigned i = 0; i < RGB_CHANNELS; ++i) {
        if (!plotLine(mean,history.seconds,history.means[i],2,colors[i],names[i]) ||
            !plotHistogramBins(hist,history.bins[i],RGB_LEVELS,-0.5f,255.5f,colors[i],names[i]) ||
            !plotHistogramStyle(hist,i,PLOT_STEP)) return false;
    }
    for (unsigned core = 0; core < CPU_CORES; ++core) {
        CpuHistory *h = &load[core];
        cpuStart(h,&box->cpu[core]);
        unsigned top = VIEW_HEIGHT+STRIP+core*CPU_HEIGHT;
        Axes *a = plotAxesRect(&charts,0,(float)top/HEIGHT,0.5f,(float)CPU_HEIGHT/HEIGHT);
        if (!a || !plotXLim(a,-CPU_SECONDS,0) || !plotYLim(a,0,h->limit)) return false;
        cpuAxes[core] = a;
        plotTitle(a,core == CPU_WKUP ? "WKUP R5F CPU usage" : "MCU R5F CPU usage");
        plotYLabel(a,"CPU (%)");
        plotXLabel(a,"Time (s)");
        for (unsigned j = 0; j < CPU_TRACES; ++j)
            if (!plotLine(a,h->seconds,h->percent[j],2,cpuColors[j],NULL)) return false;
    }
    return true;
}

static bool cpuLegend(Graphics *g, Canvas screen, unsigned core)
{
    static const char *const tasks[CPU_CORES][CPU_TRACES] = {
        {"Plot","CLI","System","Total"}, {"Render","Camera","System","Total"}
    };
    const CpuHistory *h = &load[core];
    int y = cpuAxes[core]->plot.y-14;
    for (unsigned j = 0; j < CPU_TRACES; ++j) {
        char text[TEXT_BYTES];
        if (h->count) {
            unsigned n = (unsigned)(h->percent[j][h->count-1]*10+0.5f);
            snprintf(text,sizeof(text),"%s %u.%u%%",tasks[core][j],n/10,n%10);
        } else snprintf(text,sizeof(text),"%s --",tasks[core][j]);
        if (!gfxText(g,screen,(Point){314+160*j,y},text,FONT18,LEFT,cpuColors[j])) return false;
    }
    return true;
}

static bool dashboard(Graphics *g, Mailbox *box, Canvas screen, bool changed, SceneClock clock)
{
    if (changed && !initDashboard(box,screen)) return false;
    if (rgbUpdate(&history,&box->frames,clock)) {
        /* A single observation has no predecessor to connect to. */
        if (history.count == 1) history.seconds[1] = NAN;
        for (unsigned i = 0; i < RGB_CHANNELS; ++i)
            if (!plotSetData(&charts.axes[0],i,history.seconds,history.means[i],
                             history.count < 2 ? 2 : history.count)) return false;
    }
    for (unsigned core = 0; core < CPU_CORES; ++core) {
        CpuHistory *h = &load[core];
        Axes *a = cpuAxes[core];
        if (!cpuUpdate(h,&box->cpu[core])) continue;
        if (a->y.max != h->limit && !plotYLim(a,0,h->limit)) return false;
        for (unsigned j = 0; j < CPU_TRACES; ++j)
            if (!plotSetData(a,j,h->seconds,h->percent[j],h->count < 2 ? 2 : h->count))
                return false;
    }
    if (!plotRender(g,&charts)) return false;
    /* The figure clears to transparent on first render. Its four panels
     * and this strip cover everything except the DSS video viewport. */
    Canvas strip = gfxCanvas(0,VIEW_HEIGHT,VIEW_WIDTH,STRIP);
    if (changed && (!gfxClear(g,strip,0xff000000U) ||
                    !gfxText(g,strip,(Point){20,29},"IMX219   1920 x 1080",FONT22,LEFT,INK) ||
                    !gfxCache(g,strip))) return false;
    for (unsigned core = 0; core < CPU_CORES; ++core)
        if (!cpuLegend(g,screen,core)) return false;
    const CameraReport *camera = &box->camera;
    CameraSettings s = camera->settings;
    unsigned rate = camera->fps10, phase = camera->fitPhase;
    unsigned gain = (s.gain*100+GAIN_ONE/2)/GAIN_ONE;
    char text[TEXT_BYTES];
    snprintf(text,sizeof(text),"%u.%u fps",rate/10,rate%10);
    if (!gfxText(g,strip,(Point){278,29},text,FONT22,LEFT,INK)) return false;
    snprintf(text,sizeof(text),"Frame %u",history.id);
    if (!gfxText(g,strip,(Point){422,29},text,FONT22,LEFT,INK)) return false;
    Canvas plot = charts.axes[0].plot;
    for (unsigned i = 0; i < RGB_CHANNELS && history.count; ++i) {
        float mean = history.means[i][history.count-1];
        snprintf(text,sizeof(text),"%s %u",names[i],(unsigned)(mean+0.5f));
        int y = plot.h-1-lroundf(mean*(plot.h-1)/255);
        if (!gfxText(g,strip,(Point){680+94*i,29},text,FONT22,LEFT,colors[i]) ||
            !gfxLine(g,plot,(Point){plot.w-5,y},(Point){plot.w-1,y},colors[i],4)) return false;
    }
    snprintf(text,sizeof(text),"Exposure %u.%03u ms",s.exposure/1000,s.exposure%1000);
    if (!gfxText(g,strip,(Point){20,60},text,FONT18,LEFT,LABEL)) return false;
    snprintf(text,sizeof(text),"Gain %u.%02ux",gain/100,gain%100);
    if (!gfxText(g,strip,(Point){278,60},text,FONT18,LEFT,LABEL)) return false;
    snprintf(text,sizeof(text),"WB  %u / %u / %u %%",(s.red*100+256)/512,
             (s.green*100+256)/512,(s.blue*100+256)/512);
    static const char *const states[] = {"Idle","Manual","Adjusting","Settled","Limited","Waiting"};
    return gfxText(g,strip,(Point){422,60},text,FONT18,LEFT,LABEL) &&
           gfxText(g,strip,(Point){680,60},phase < sizeof(states)/sizeof(*states) ?
                   states[phase] : "-",FONT18,LEFT,phase == FIT_LIMIT ? 0xffbd63 : LABEL);
}

bool drawScene(Graphics *g, Mailbox *box, unsigned scene, bool changed, uint32_t ms, SceneClock clock)
{
    Canvas screen = gfxCanvas(0,0,WIDTH,HEIGHT);
    if (scene == RGB_BARS) {
        /* No CAMERA_VIEW: the normal plot plane scans XRGB at 1:1. */
        if (!changed) return true;
        for (unsigned i = 0; i < BAR_COUNT; ++i)
            if (!gfxClear(g,gfxCanvas(i*BAR_WIDTH,0,BAR_WIDTH,HEIGHT),rgbBar(i))) return false;
        return gfxCache(g,screen);
    }
    if (scene == IMAGES) return images(g,&box->frames,screen,changed,ms);
    if (scene == DASHBOARD)
        return gfxCameraView(g,gfxCanvas(0,0,VIEW_WIDTH,VIEW_HEIGHT)) &&
               dashboard(g,box,screen,changed,clock);
    if (scene == PREVIEW && !gfxCameraView(g,screen)) return false;
    if (changed && (!gfxClear(g,screen,0) || !gfxCache(g,screen))) return false;
    if (scene == RAW_VIEW) return diagnostic(g,&box->frames,screen);
    if (scene == PREVIEW && (box->camera.state == CAMERA_PATTERN || box->camera.bars)) return true;
    int x = WIDTH/2, y = HEIGHT/2;
    return gfxLine(g,screen,(Point){x-18,y},(Point){x+18,y},0x00ffb0,2) &&
           gfxLine(g,screen,(Point){x,y-18},(Point){x,y+18},0x00ffb0,2);
}
