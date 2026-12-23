#include "scenes.h"
#include "pairing.h"
#include "cpu.h"
#include "pattern.h"
#include "segment.h"
#include "plot.h"
#include "imagenet.h"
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
static CpuHistory load[CPU_CORES+1]; /* R5F pair, then C75 */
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

enum { PREPARE, INFER, RENDER, TIMINGS };
static struct {
    uint32_t ms[CPU_POINTS], lastCount;
    float seconds[CPU_POINTS], values[TIMINGS][CPU_POINTS];
    unsigned count;
} times;

static const CpuFeed *feed(const Mailbox *box, unsigned i)
{
    return i == CPU_CORES ? &box->ai.cpu : &box->cpu[i];
}

static bool initInference(const Mailbox *box, Canvas screen)
{
    static const char *const stages[] = {"Preprocess","Inference","Render"};
    static const char *const cores[] = {"WKUP R5F","MCU R5F","C75"};
    charts = plotFigure(screen);
    Axes *timing = plotSubplot(&charts,4,2,6);
    Axes *usage = plotSubplot(&charts,4,2,8);
    if (!timing || !usage || !plotXLim(timing,-CPU_SECONDS,0) ||
        !plotXLim(usage,-CPU_SECONDS,0) || !plotYLim(usage,0,100)) return false;
    plotTitle(timing,"Processing time");
    plotYLabel(timing,"Time (ms)");
    plotXLabel(timing,"Time (s)");
    plotHysteresis(timing,true);
    plotTitle(usage,"Processor utilization");
    plotYLabel(usage,"Busy (%)");
    plotXLabel(usage,"Time (s)");
    memset(&times,0,sizeof(times));
    times.seconds[0] = times.seconds[1] = NAN;
    times.lastCount = box->ai.count;
    for (unsigned i = 0; i < TIMINGS; ++i)
        if (!plotLine(timing,times.seconds,times.values[i],2,cpuColors[i],stages[i])) return false;
    for (unsigned i = 0; i <= CPU_CORES; ++i) {
        cpuStart(&load[i],feed(box,i));
        if (!plotLine(usage,load[i].seconds,load[i].percent[CPU_BUSY],2,cpuColors[i],cores[i]))
            return false;
    }
    return true;
}

static bool updateTiming(uint32_t ms, const Mailbox *box, uint32_t n, AiSample sample)
{
    if (times.count && ms-times.ms[times.count-1] < CPU_PERIOD_MS) return true;
    unsigned first = times.count == CPU_POINTS ? 1 : 0;
    while (first < times.count && ms-times.ms[first] > CPU_SECONDS*1000U) ++first;
    unsigned i = times.count-first;
    if (first) {
        memmove(times.ms,times.ms+first,i*sizeof(uint32_t));
        for (unsigned k = 0; k < TIMINGS; ++k)
            memmove(times.values[k],times.values[k]+first,i*sizeof(float));
    }
    times.count = i+1;
    times.ms[i] = ms;
    times.values[PREPARE][i] = n == times.lastCount ? NAN : sample.prepUs*0.001f;
    times.values[INFER][i] = n == times.lastCount ? NAN : sample.inferenceUs*0.001f;
    times.values[RENDER][i] = box->graphics.renderUs*0.001f;
    times.lastCount = n;
    if (!i) times.seconds[1] = NAN;
    for (unsigned j = 0; j <= i; ++j)
        times.seconds[j] = -(float)(ms-times.ms[j])*0.001f;
    for (unsigned k = 0; k < TIMINGS; ++k)
        if (!plotSetData(&charts.axes[0],k,times.seconds,times.values[k],i ? i+1 : 2)) return false;
    return true;
}

static bool annotate(Graphics *g, const YoloOverlay *o, const VisionResult *v, Canvas panel, unsigned visible);
static bool visionPanel(Graphics *g, const YoloOverlay *o, const VisionResult *v, const Mailbox *box,
                        const AiSample *sample, unsigned visible, bool changed);
static bool histogram(Graphics *g, unsigned scene, const uint16_t *values, bool changed,
                      const char *subtitle, const char *detail);

static bool alignmentGrid(Graphics *g, Canvas panel)
{
    for (int n = 1; n < 4; ++n) {
        int x = panel.w*n/4, y = panel.h*n/4;
        uint32_t color = n == 2 ? 0xffcc44 : 0x38e0ee;
        if (!gfxLine(g,panel,(Point){x,0},(Point){x,panel.h-1},color,1) ||
            !gfxLine(g,panel,(Point){0,y},(Point){panel.w-1,y},color,1)) return false;
    }
    return true;
}

static bool inference(Graphics *g, Mailbox *box, Canvas screen, bool changed, uint32_t ms, unsigned scene)
{
    bool yolo = scene != SEGMENTATION;
    bool full = box->result.vision.fullscreen;
    static bool wasFull;
    changed |= full != wasFull;
    wasFull = full;
    if (changed) g->batch.flags |= RESET_TARGETS;
    if (changed && !initInference(box,screen)) return false;
    AiSample sample;
    uint32_t n = aiRead(&box->ai,&sample);
    if (!updateTiming(ms,box,n,sample)) return false;
    for (unsigned i = 0; i <= CPU_CORES; ++i) {
        CpuHistory *h = &load[i];
        if (cpuUpdate(h,feed(box,i)) &&
            !plotSetData(&charts.axes[1],i,h->seconds,h->percent[CPU_BUSY],h->count < 2 ? 2 : h->count))
            return false;
    }
    Canvas camera = gfxCanvas(0,0,VIEW_WIDTH,VIEW_HEIGHT);
    Canvas panel = full ? screen : gfxCanvas(0,VIEW_HEIGHT,VIEW_WIDTH,VIEW_HEIGHT);
    FrameHandle h = frameAcquireLatest(&box->frames,AI_IMAGE,APPLICATION);
    const FrameInfo *info = frameInfo(&box->frames,h);
    /* A mode switch can race a publication from the previous model. */
    unsigned width = yolo ? VIEW_WIDTH : AI_OUTPUT, height = yolo ? VIEW_HEIGHT : AI_OUTPUT;
    if (info && (info->width != width || info->height != height ||
                 box->result.results[h.slot].scene != scene)) {
        frameRelease(&box->frames,h,APPLICATION);
        info = NULL;
    }
    FrameHandle source = info && !full && pairedScene(scene) ? box->source[h.slot] : (FrameHandle){0};
    bool view;
    if (source.generation) {
        const FrameInfo *capture = frameInfo(&box->frames,source);
        view = capture && capture->id == info->id && capture->timestamp == info->timestamp &&
               gfxCameraFrame(g,camera,&box->frames,source);
    } else view = gfxCameraView(g,camera);
    /* Plot initialization clears the background. Pin the source first so
     * even an automatic batch flush keeps the snapshot associated with it. */
    if (!view || (!full && changed && !plotRender(g,&charts))) {
        if (info) frameRelease(&box->frames,h,APPLICATION);
        return false;
    }
    YoloOverlay overlay = {0};
    VisionResult result = {.scene=scene};
    char text[TEXT_BYTES];
    unsigned state = box->ai.state;
    if (info) {
        /* Undo the model's square resize over the entire 16:9 field. */
        ImageDraw d = {h,{0,0,width,height},{0,0,panel.w,panel.h},
                       OPAQUE_IMAGE | (yolo ? 0 : INDEX_MAP),255};
        if (yolo) {
            overlay = box->result.overlay[h.slot];
            result = box->result.results[h.slot];
        } else if (!full) {
            /* Copy while the mask is pinned: the DSP may reuse this slot
             * as soon as both the application and renderer release it. */
            memcpy(result.maskCounts,box->result.results[h.slot].maskCounts,sizeof(result.maskCounts));
            snprintf(text,sizeof(text),"DeepLabV3 Lite    Frame %u",info->id);
        }
        bool ok = gfxDrawFrame(g,panel,&box->frames,d);
        frameRelease(&box->frames,h,APPLICATION);
        if (!ok) return false;
    } else {
        if (!gfxClear(g,panel,0xff111820U)) return false;
        if (state == AI_FAILED)
            snprintf(text,sizeof(text),"C75 error: %s (%d)",aiStage(box->ai.failedAt),(int)box->ai.error);
        else snprintf(text,sizeof(text),"Waiting: %s / %s",visionModel(scene)->title,aiStage(state));
    }
    if (!full && !changed && !plotRender(g,&charts)) return false;
    if (box->grid && info && (!alignmentGrid(g,panel) || (!full && !alignmentGrid(g,camera))))
        return false;
    if (full && !info) return gfxText(g,panel,(Point){WIDTH/2,HEIGHT/2},text,FONT32,CENTER,INK);
    if (yolo) {
        unsigned threshold = boxThreshold(box);
        unsigned visible = info ? visibleBoxes(&overlay,threshold) : 0;
        if (info) {
            if (!box->result.vision.hide && !annotate(g,&overlay,&result,panel,visible)) return false;
        } else if (!gfxText(g,panel,(Point){VIEW_WIDTH/2,VIEW_HEIGHT/2},text,FONT22,CENTER,INK))
            return false;
        if (full) return true;
        if (scene != YOLO) return visionPanel(g,&overlay,&result,box,&sample,visible,changed);
        unsigned fps = box->camera.fps10;
        snprintf(text,sizeof(text),"YOLOX %u.%u fps   Boxes: %u @ %u%%",
                 fps/10,fps%10,visible,threshold);
        char detail[TEXT_BYTES];
        snprintf(detail,sizeof(detail),"C75 %u.%u ms    %u.%u fps",sample.inferenceUs/1000,
                 sample.inferenceUs%1000/100,sample.fps10/10,sample.fps10%10);
        return histogram(g,YOLO,info ? overlay.scores : NULL,changed,text,info ? detail : NULL);
    }
    if (full) return true;
    Canvas strip = gfxCanvas(0,HEIGHT-36,VIEW_WIDTH,36);
    if (!gfxClear(g,strip,0xff10161fU) ||
        !gfxText(g,strip,(Point){16,25},text,FONT18,LEFT,INK)) return false;
    unsigned fps = box->camera.fps10;
    snprintf(text,sizeof(text),"Camera %u.%u fps",fps/10,fps%10);
    if (!gfxText(g,strip,(Point){370,25},text,FONT18,LEFT,LABEL)) return false;
    snprintf(text,sizeof(text),"%u x %u mask    %u pixels total",AI_OUTPUT,AI_OUTPUT,AI_OUTPUT*AI_OUTPUT);
    if (!histogram(g,SEGMENTATION,info ? result.maskCounts : NULL,changed,text,NULL)) return false;
    if (!info) return true;
    snprintf(text,sizeof(text),"C75 %u.%u ms    %u.%u fps",sample.inferenceUs/1000,
             sample.inferenceUs%1000/100,sample.fps10/10,sample.fps10%10);
    return gfxText(g,strip,(Point){VIEW_WIDTH-16,25},text,FONT18,RIGHT,cpuColors[0]);
}

/* OD-8200 emits contiguous model indices, not sparse COCO category IDs. */
static const char *const coco[] = {
    "person","bicycle","car","motorcycle","airplane","bus","train","truck","boat","traffic light",
    "fire hydrant","stop sign","parking meter","bench","bird","cat","dog","horse","sheep","cow",
    "elephant","bear","zebra","giraffe","backpack","umbrella","handbag","tie","suitcase","frisbee",
    "skis","snowboard","sports ball","kite","baseball bat","baseball glove","skateboard","surfboard",
    "tennis racket","bottle","wine glass","cup","fork","knife","spoon","bowl","banana","apple",
    "sandwich","orange","broccoli","carrot","hot dog","pizza","donut","cake","chair","couch",
    "potted plant","bed","dining table","toilet","tv","laptop","mouse","remote","keyboard",
    "cell phone","microwave","oven","toaster","sink","refrigerator","book","clock","vase",
    "scissors","teddy bear","hair drier","toothbrush"
};
_Static_assert(sizeof(coco)/sizeof(coco[0]) == YOLO_CLASSES,"COCO labels");

const char *detectionName(unsigned id)
{
    return id < YOLO_CLASSES ? coco[id] : "unknown";
}

const char *predictionName(unsigned scene, unsigned id)
{
    /* SS-8610 reserves label 0 for background and groups all ADE20K
     * classes beyond the first 31 into that label. */
    static const char *const ade[] = {
        "background","wall","building","sky","floor","tree","ceiling","road",
        "bed","window","grass","cabinet","sidewalk","person","ground","door",
        "table","mountain","plant","curtain","chair","car","water","painting",
        "sofa","shelf","house","sea","mirror","rug","field","armchair"
    };
    _Static_assert(sizeof(ade)/sizeof(*ade) == AI_CLASSES,"ADE20K32 labels");
    static const char *const objects[OBJECT_CLASSES] = {
        "coffee can","cracker box","sugar box","soup can","mustard","tuna can","pudding box",
        "gelatin box","meat can","banana","pitcher","cleanser","bowl","mug","power drill",
        "wood block","scissors","marker","large clamp","XL clamp","foam brick"
    };
    if (scene == SEGMENTATION) return id < AI_CLASSES ? ade[id] : "unknown";
    if (scene == CLASSIFY) return id < 1000 ? imagenet[id] : "unknown";
    if (scene == POSE6D) return id < OBJECT_CLASSES ? objects[id] : "unknown";
    if (scene == FACES) return "face";
    return detectionName(id);
}

/* Draw in panel-local coordinates. The rasterizer adds the canvas origin
 * exactly once, including when the result occupies the lower-left panel. */
static Point panelPoint(Canvas c, int x, int y)
{
    return (Point){imagePanel(x,WIDTH,c.w),imagePanel(y,HEIGHT,c.h)};
}

static bool skeleton(Graphics *g, Canvas c, const Joint *j)
{
    static const uint8_t links[][2] = {{0,1},{0,2},{1,3},{2,4},{5,6},{5,7},{7,9},{6,8},
        {8,10},{5,11},{6,12},{11,12},{11,13},{13,15},{12,14},{14,16}};
    for (unsigned i = 0; i < sizeof(links)/sizeof(*links); ++i) {
        Joint a = j[links[i][0]], b = j[links[i][1]];
        if (a.score < 2500 || b.score < 2500) continue;
        unsigned color = i < 5 ? 0xfbd456 : links[i][1]%2 ? 0x49e0ba : 0xff718f;
        if (!gfxLine(g,c,panelPoint(c,a.x,a.y),panelPoint(c,b.x,b.y),color,3)) return false;
    }
    for (unsigned k = 0; k < JOINTS; ++k) {
        if (j[k].score < 2500) continue;
        Point p = panelPoint(c,j[k].x,j[k].y);
        int x = p.x, y = p.y;
        if (!gfxLine(g,c,(Point){x-2,y},(Point){x+2,y},j[k].score > 5000 ? INK : 0xffbb45,6))
            return false;
    }
    return true;
}

static bool cuboid(Graphics *g, Canvas c, const ObjectPose *p)
{
    const uint32_t axes[] = {0xff5050,0x44e394,0x429bff};
    Point points[12];
    for (unsigned i = 0; i < 12; ++i)
        points[i] = panelPoint(c,p->points[i][0],p->points[i][1]);
    for (unsigned i = 0; i < 3; ++i) {
        for (unsigned k = 0; k < 8; ++k)
            if (!(k & (1U<<i)) && !gfxLine(g,c,points[k],points[k|(1U<<i)],0xffd15c,2)) return false;
        if (!gfxLine(g,c,points[8],points[9+i],axes[i],4)) return false;
    }
    return true;
}

static bool annotate(Graphics *g, const YoloOverlay *overlay, const VisionResult *v, Canvas panel, unsigned visible)
{
    char text[TEXT_BYTES];
    if (v->scene == CLASSIFY) {
        ImageTransform m = visionTransform(CLASSIFY);
        Point a = panelPoint(panel,m.left,m.top);
        Point z = panelPoint(panel,m.left+m.width,m.top+m.height);
        int l = a.x, t = a.y, r = z.x, b = z.y;
        Point crop[] = {{l,t},{r,t},{r,b},{l,b},{l,t}};
        Prediction p = v->rank[0];
        snprintf(text,sizeof(text),"%s  %u.%02u%%",predictionName(CLASSIFY,p.id),p.score/100,p.score%100);
        return gfxPolyline(g,panel,crop,5,0x4de391,2) &&
               gfxText(g,panel,(Point){l,t-9},text,FONT22,LEFT,INK);
    }
    if (v->scene == DEPTH) {
        int x = panel.w/2, y = panel.h/2;
        snprintf(text,sizeof(text),"Relative depth: %u.%02u",v->center100/100,v->center100%100);
        return gfxLine(g,panel,(Point){x-9,y},(Point){x+9,y},INK,2) &&
               gfxLine(g,panel,(Point){x,y-9},(Point){x,y+9},INK,2) &&
               gfxText(g,panel,(Point){x,y+38},text,FONT22,CENTER,INK);
    }
    if (v->scene == TRACKING && !gfxLine(g,panel,panelPoint(panel,v->line,0),
        panelPoint(panel,v->line,HEIGHT-1),0xffdd55,2)) return false;
    if (v->scene == POSE && visible && v->wrist.count > 1) {
        Point path[TRAIL];
        for (unsigned i = 0; i < v->wrist.count; ++i)
            path[i] = panelPoint(panel,v->wrist.x[i],v->wrist.y[i]);
        if (!gfxPolyline(g,panel,path,v->wrist.count,0xffbe55,2)) return false;
    }
    for (unsigned i = 0; i < visible; ++i) {
        Detection d = overlay->boxes[i];
        if (d.category >= YOLO_CLASSES || d.right >= WIDTH || d.bottom >= HEIGHT ||
            d.left >= d.right || d.top >= d.bottom) continue;
        Point a = panelPoint(panel,d.left,d.top), z = panelPoint(panel,d.right,d.bottom);
        int l = a.x, r = z.x, t = a.y, b = z.y;
        Point edge[] = {{l,t},{r,t},{r,b},{l,b},{l,t}};
        uint32_t color = cpuColors[d.category%4];
        unsigned score = d.score;
        if (v->scene == TRACKING) {
            const Trail *p = &v->trails[i];
            if (!p->id) continue;
            Point trail[TRAIL];
            color = cpuColors[p->id%4];
            for (unsigned k = 0; k < p->count; ++k)
                trail[k] = panelPoint(panel,p->x[k],p->y[k]);
            if (p->count > 1 && !gfxPolyline(g,panel,trail,p->count,color,3)) return false;
            snprintf(text,sizeof(text),"#%u %s",p->id,detectionName(d.category));
        } else snprintf(text,sizeof(text),"%s %u.%02u%%",predictionName(v->scene,d.category),score/100,score%100);
        if (v->scene == POSE && !skeleton(g,panel,v->joints[i])) return false;
        if (v->scene == POSE6D && !cuboid(g,panel,&v->objects[i])) return false;
        int width = 18+11*strlen(text);
        int x = l+width > panel.w ? panel.w-width : l;
        int y = t >= 27 ? t-27 : t+2;
        Canvas tag = gfxCanvas(panel.x+x,panel.y+y,width,25);
        if ((v->scene != POSE6D && !gfxPolyline(g,panel,edge,5,color,2)) || !gfxClear(g,tag,0xff10161fU) ||
            !gfxText(g,tag,(Point){7,19},text,FONT18,LEFT,color)) return false;
    }
    return true;
}

static bool visionPanel(Graphics *g, const YoloOverlay *o, const VisionResult *v, const Mailbox *box,
                        const AiSample *sample, unsigned visible, bool changed)
{
    Canvas c = gfxCanvas(VIEW_WIDTH,0,VIEW_WIDTH,VIEW_HEIGHT);
    char text[TEXT_BYTES];
    unsigned scene = v->scene;
    if (changed && (!gfxClear(g,c,0xff10161f) ||
        !gfxText(g,c,(Point){28,42},visionModel(scene)->title,FONT32,LEFT,INK) ||
        !gfxLine(g,c,(Point){28,94},(Point){930,94},0x36445a,1) || !gfxCache(g,c))) return false;
    snprintf(text,sizeof(text),"%u.%u fps   IRQ to result %u.%u ms",sample->fps10/10,sample->fps10%10,
             sample->latencyUs/1000,sample->latencyUs/100%10);
    if (!gfxText(g,c,(Point){928,40},text,FONT22,RIGHT,cpuColors[0])) return false;
    if (scene == CLASSIFY) snprintf(text,sizeof(text),"ImageNet top 10   /   peak history");
    else if (scene == POSE) snprintf(text,sizeof(text),"%u people    L elbow %u deg    Reps %u",visible,v->elbow,v->reps);
    else if (scene == TRACKING) snprintf(text,sizeof(text),"Line %u%%    Left %u    Right %u",
                                         v->line*100/WIDTH,v->left,v->right);
    else if (scene == DEPTH) snprintf(text,sizeof(text),"Relative depth   /   %s    %s",
                                     box->result.vision.palette ? "Gray" : "Color",box->result.vision.contours ? "Contours" : "");
    else if (scene == POSE6D) snprintf(text,sizeof(text),"YCB-V   %s   dZ %u mm",
                                      box->result.vision.fx ? "Custom lens" : "Training lens",v->jitter100/100);
    else snprintf(text,sizeof(text),"Faces: %u   Threshold: %u%%   Mosaic: %s",visible,boxThreshold(box),
                  box->result.vision.pixelate ? "on" : "off");
    if (!gfxText(g,c,(Point){28,78},text,FONT22,LEFT,LABEL)) return false;
    if (box->result.vision.frozen && !gfxText(g,c,(Point){928,78},"Frozen",FONT22,RIGHT,0xffbb45)) return false;
    if (scene == DEPTH) {
        snprintf(text,sizeof(text),"%u.%02u",v->center100/100,v->center100%100);
        if (!gfxText(g,c,(Point){480,198},"Center sample",FONT26,CENTER,LABEL) ||
            !gfxText(g,c,(Point){480,274},text,FONT52,CENTER,INK)) return false;
        for (unsigned i = 0; i < 64; ++i)
            if (!gfxClear(g,gfxCanvas(c.x+96+12*i,350,12,42),depthColor(i*4,box->result.vision.palette))) return false;
        snprintf(text,sizeof(text),"Near %u.%02u",v->near100/100,v->near100%100);
        if (!gfxText(g,c,(Point){96,430},text,FONT22,LEFT,LABEL)) return false;
        snprintf(text,sizeof(text),"Far %u.%02u",v->far100/100,v->far100%100);
        return gfxText(g,c,(Point){864,430},text,FONT22,RIGHT,LABEL);
    }
    if (scene != CLASSIFY && !visible)
        return gfxText(g,c,(Point){480,298},"No detections above threshold",FONT26,CENTER,LABEL);
    static const char *const joints[] = {"Nose","L eye","R eye","L ear","R ear","L shoulder","R shoulder",
        "L elbow","R elbow","L wrist","R wrist","L hip","R hip","L knee","R knee","L ankle","R ankle"};
    unsigned rows = scene == CLASSIFY ? 10 : scene == POSE ? JOINTS : visible > 10 ? 10 : visible;
    for (unsigned i = 0; i < rows; ++i) {
        int x = scene == POSE && i >= 9 ? 480 : 0;
        int y = 134+(x ? i-9 : i)*40;
        unsigned score = o->boxes[i%MAX_BOXES].score;
        if (scene == CLASSIFY) {
            if (!v->samples) return true;
            score = v->rank[i].score;
            snprintf(text,sizeof(text),"%s",predictionName(scene,v->rank[i].id));
        } else if (scene == POSE) {
            score = v->joints[0][i].score;
            snprintf(text,sizeof(text),"%s",joints[i]);
        } else if (scene == TRACKING) {
            const Trail *p = &v->trails[i];
            snprintf(text,sizeof(text),"#%u  %s  %u ms  (%d,%d) px/s",p->id,detectionName(o->boxes[i].category),
                     p->ageMs,(int)p->vx,(int)p->vy);
        } else if (scene == POSE6D) {
            const float *t = v->objects[i].translation;
            snprintf(text,sizeof(text),"%s  XYZ (%d,%d,%d) mm",predictionName(scene,o->boxes[i].category),
                     (int)t[0],(int)t[1],(int)t[2]);
        } else snprintf(text,sizeof(text),"Face %u  /  %u x %u",i+1,o->boxes[i].right-o->boxes[i].left,
                        o->boxes[i].bottom-o->boxes[i].top);
        if (!gfxText(g,c,(Point){x+28,y},text,FONT22,LEFT,INK)) return false;
        int start = scene == POSE ? 156 : scene == TRACKING || scene == POSE6D ? 560 : 310;
        int end = scene == POSE ? 350 : 820;
        unsigned length = (end-start)*score/FULL_SCORE;
        if (length && !gfxClear(g,gfxCanvas(c.x+x+start,y-15,length,16),0xff49d6b7)) return false;
        snprintf(text,sizeof(text),"%u.%02u%%",score/100,score%100);
        if (!gfxText(g,c,(Point){x+end+104,y},text,FONT18,RIGHT,LABEL)) return false;
    }
    if (scene == CLASSIFY && v->samples > 1) {
        Point history[48];
        for (unsigned i = 0; i < v->samples; ++i)
            history[i] = (Point){444+7*i,85-v->history[i]*34/FULL_SCORE};
        return gfxPolyline(g,c,history,v->samples,0xffbb45,2);
    }
    if (scene == POSE6D && visible) {
        const float *r = v->objects[0].rotation;
        for (unsigned j = 0; j < 3; ++j) {
            snprintf(text,sizeof(text),"R x 1000    [ %d   %d   %d ]",(int)(r[j]*1000),
                     (int)(r[3+j]*1000),(int)(r[6+j]*1000));
            if (!gfxText(g,c,(Point){28,410+36*j},text,FONT22,LEFT,LABEL)) return false;
        }
    }
    return true;
}

static bool histogram(Graphics *g, unsigned scene, const uint16_t *values, bool changed,
                      const char *subtitle, const char *detail)
{
    Canvas c = gfxCanvas(VIEW_WIDTH,0,VIEW_WIDTH,VIEW_HEIGHT);
    enum { LEFT_EDGE = 212, BAR_LENGTH = 600, FIRST = 121, STEP = 41 };
    bool mask = scene == SEGMENTATION;
    unsigned maximum = mask ? AI_OUTPUT*AI_OUTPUT : FULL_SCORE;
    char text[TEXT_BYTES];
    if (changed) {
        if (!gfxClear(g,c,0xff000000U) ||
            !gfxText(g,c,(Point){30,38},mask ? "Top 10 classes" : "Top 10 predictions",FONT32,LEFT,INK) ||
            !gfxText(g,c,(Point){VIEW_WIDTH-30,37},mask ? "Pixels by class" : "Confidence by class",
                     FONT22,RIGHT,LABEL) ||
            !gfxLine(g,c,(Point){30,78},(Point){VIEW_WIDTH-30,78},0x353b45,1)) return false;
        for (unsigned tick = 0; tick <= 4; ++tick) {
            int x = LEFT_EDGE+tick*BAR_LENGTH/4;
            if (mask) snprintf(text,sizeof(text),"%u",tick*maximum/4);
            else snprintf(text,sizeof(text),"%u%%",tick*25);
            if (!gfxText(g,c,(Point){x,103},text,FONT18,CENTER,LABEL) ||
                !gfxLine(g,c,(Point){x,111},(Point){x,520},0x292e35,1)) return false;
        }
        if (!gfxCache(g,c)) return false;
    }
    if (!gfxText(g,c,(Point){30,66},subtitle,FONT18,LEFT,LABEL)) return false;
    if (detail && !gfxText(g,c,(Point){VIEW_WIDTH-30,66},detail,FONT18,RIGHT,cpuColors[0])) return false;
    if (!values) return true;
    unsigned ids[TOP_CLASSES];
    unsigned n = topClasses(values,mask ? AI_CLASSES : YOLO_CLASSES,ids);
    if (!n)
        return gfxText(g,c,(Point){VIEW_WIDTH/2,310},mask ? "No mask pixels" : "No predictions at 1% confidence or higher",
                       FONT22,CENTER,LABEL);
    for (unsigned i = 0; i < n; ++i) {
        unsigned id = ids[i], value = values[id];
        int y = FIRST+i*STEP;
        unsigned w = (BAR_LENGTH*value+maximum/2)/maximum;
        uint32_t color;
        if (mask) {
            color = maskColor(id);
            snprintf(text,sizeof(text),"%u",value);
            /* A swatch keeps the key legible even for a one-pixel bar. */
            if (!gfxClear(g,gfxCanvas(c.x+30,y+3,14,14),color)) return false;
        } else {
            color = value >= 5000 ? 0x4de391 : value >= 2000 ? 0xff9f43 : 0xff6066;
            snprintf(text,sizeof(text),"%u.%02u%%",value/100,value%100);
        }
        if (!gfxText(g,c,(Point){LEFT_EDGE-18,y+19},predictionName(scene,id),FONT22,RIGHT,INK) ||
            !gfxClear(g,gfxCanvas(c.x+LEFT_EDGE,y,w ? w : 1,20),0xff000000U|color) ||
            !gfxText(g,c,(Point){VIEW_WIDTH-30,y+19},text,FONT22,RIGHT,mask ? INK : color)) return false;
    }
    return true;
}

bool drawScene(Graphics *g, Mailbox *box, unsigned scene, bool changed, uint32_t ms, SceneClock clock)
{
    Canvas screen = gfxCanvas(0,0,WIDTH,HEIGHT);
    if (inferenceScene(scene)) return inference(g,box,screen,changed,ms,scene);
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
