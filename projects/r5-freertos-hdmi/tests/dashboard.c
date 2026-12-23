#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <string.h>
#include "scenes.h"
#include "render.h"
#include "pattern.h"
#include "color.h"
#include "cpu.h"
#include "segment.h"
#include "detect.h"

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

static void checkMaskBars(const uint32_t *surface, const uint16_t *counts)
{
    unsigned ids[TOP_CLASSES];
    unsigned n = topClasses(counts,AI_CLASSES,ids);
    for (unsigned i = 0; i < TOP_CLASSES; ++i) {
        const uint32_t *row = surface+(130+i*41)*WIDTH+WIDTH/2;
        if (i >= n) {
            assert(row[30] == 0xff000000 && row[213] == 0xff000000);
            continue;
        }
        uint32_t color = maskColor(ids[i]);
        unsigned width = (600*counts[ids[i]]+8192)/16384;
        if (!width) width = 1;
        assert(row[30] == color && row[212] == color);
        assert(row[212+width-1] == color && row[212+width] != color);
    }
}

static void segmentation(const char *path)
{
    uint8_t labels[AI_OUTPUT*AI_OUTPUT];
    FILE *file = fopen(path,"rb");
    assert(file && fread(labels,1,sizeof(labels),file) == sizeof(labels) && !fclose(file));
    assert(maskChecksum(labels) == AI_BAR_CHECKSUM);
    FrameStore *frames = &box.frames;
    FrameInfo format = {AI_OUTPUT,AI_OUTPUT,AI_OUTPUT*4,ARGB8888,0,0};
    FrameHandle h = frameBegin(frames,AI_IMAGE,format);
    uint32_t *pixels = (uint32_t *)framePixels(h);
    VisionResult *result = &box.result.results[h.slot];
    result->scene = SEGMENTATION;
    assert(colorMask(pixels,labels,result->maskCounts));
    assert(result->maskCounts[0] == 1317 && result->maskCounts[1] == 14754 &&
           result->maskCounts[3] == 313);
    assert(!strcmp(predictionName(SEGMENTATION,0),"background"));
    assert(!strcmp(predictionName(SEGMENTATION,1),"wall"));
    assert(!strcmp(predictionName(SEGMENTATION,13),"person"));
    assert(!strcmp(predictionName(SEGMENTATION,31),"armchair"));
    assert(!strcmp(predictionName(SEGMENTATION,32),"unknown"));
    box.ai.state = AI_INIT;
    gfxBegin(&g,submit,NULL);
    assert(drawScene(&g,&box,SEGMENTATION,true,0,(SceneClock){0}) && gfxPresent(&g));
    assert(r.buffers[r.back].pixels[WIDTH*600] == 0xff111820);
    assert(framePublishCpu(frames,h,42,50));
    box.ai.state = AI_RUN;
    for (unsigned i = 1; i <= 56; ++i) {
        if (i%4 == 0) {
            FrameHandle next = frameBegin(frames,AI_IMAGE,format);
            uint32_t *updated = (uint32_t *)framePixels(next);
            labels[i*AI_OUTPUT+i] = i/4;
            labels[i*AI_OUTPUT+i+3] = 31;
            result = &box.result.results[next.slot];
            result->scene = SEGMENTATION;
            assert(colorMask(updated,labels,result->maskCounts));
            assert(framePublishCpu(frames,next,42+i,50+i));
            h = next;
            pixels = updated;
        }
        box.ai.sample[i&1] = (AiSample){.id=42,.prepUs=1400+i*10,.inferenceUs=20000+i*80,.fps10=300};
        box.ai.count = i;
        box.graphics.renderUs = 7700+i*60;
        CpuSample cpu = {i*200000,200000,180000,0,0};
        cpuPublish(&box.cpu[CPU_WKUP],cpu);
        cpu.idle = 80000;
        cpuPublish(&box.cpu[CPU_MCU],cpu);
        cpu.idle = 40000;
        cpuPublish(&box.ai.cpu,cpu);
        r.back = i%3;
        gfxBegin(&g,submit,NULL);
        assert(drawScene(&g,&box,SEGMENTATION,false,i*200,(SceneClock){0}));
        if (i == 1) {
            bool name = false, count = false;
            for (unsigned k = 0; k < g.batch.commands; ++k) {
                Command *cmd = &g.batch.cmd[k];
                if (cmd->op != TEXT) continue;
                name |= !strcmp(cmd->text,"wall");
                count |= !strcmp(cmd->text,"14754");
            }
            assert(name && count);
        }
        assert(gfxPresent(&g));
        checkMaskBars(r.buffers[r.back].pixels,result->maskCounts);
        assert(!frames->bank[AI_IMAGE].slots[h.slot].refs[APPLICATION]);
        assert(!frames->bank[AI_IMAGE].slots[h.slot].refs[SUBMISSION]);
        assert(r.sample.indexed && r.sample.imageGeneration == h.generation && r.sample.imageId == 42+i/4*4);
        assert(r.sample.captureTime == 50+i/4*4);
        assert(r.buffers[r.back].intactRows == HEIGHT/2-36);
        assert(!r.video.x && !r.video.y && r.video.w == 960 && r.video.h == 540);
    }
    const uint32_t *surface = r.buffers[r.back].pixels;
    unsigned traces[2][3] = {0};
    const unsigned colors[] = {0x5ce0bd,0xff9f43,0xc19bff};
    for (unsigned y = 0; y < HEIGHT; ++y) {
        for (unsigned x = 0; x < WIDTH; ++x) {
            unsigned pixel = surface[y*WIDTH+x];
            if (x >= WIDTH/2) {
                assert(pixel>>24 == 255);
                if (y >= HEIGHT/2)
                    for (unsigned k = 0; k < 3; ++k)
                        if ((pixel&0xffffff) == colors[k]) ++traces[(y-HEIGHT/2)/(HEIGHT/4)][k];
            } else if (y < HEIGHT/2) assert(!pixel);
            else if (y < HEIGHT-36) {
                unsigned row = ((y-HEIGHT/2)*2+1)*AI_OUTPUT/HEIGHT;
                assert(pixel == pixels[row*AI_OUTPUT+(2*x+1)*AI_OUTPUT/WIDTH]);
            }
        }
    }
    for (unsigned i = 0; i < 2; ++i)
        for (unsigned j = 0; j < 3; ++j) assert(traces[i][j] > 100);
    /* Replace a full top ten with one class, reusing each scanout buffer. */
    unsigned ids[TOP_CLASSES];
    assert(topClasses(result->maskCounts,AI_CLASSES,ids) == TOP_CLASSES);
    FrameHandle next = frameBegin(frames,AI_IMAGE,format);
    result = &box.result.results[next.slot];
    result->scene = SEGMENTATION;
    memset(labels,13,sizeof(labels));
    pixels = (uint32_t *)framePixels(next);
    assert(colorMask(pixels,labels,result->maskCounts));
    assert(result->maskCounts[13] == sizeof(labels) && topClasses(result->maskCounts,AI_CLASSES,ids) == 1);
    assert(pixels[0] == 0xff9a733f);
    assert(framePublishCpu(frames,next,120,150));
    for (unsigned i = 0; i < 3; ++i) {
        r.back = i;
        gfxBegin(&g,submit,NULL);
        assert(drawScene(&g,&box,SEGMENTATION,false,11600,(SceneClock){0}) && gfxPresent(&g));
        checkMaskBars(r.buffers[i].pixels,result->maskCounts);
    }
    labels[0] = AI_CLASSES;
    uint16_t bins[AI_CLASSES];
    assert(!colorMask(pixels,labels,bins));
    frameUnpublish(frames,AI_IMAGE);
    box.ai.state = AI_FAILED;
    gfxBegin(&g,submit,NULL);
    assert(drawScene(&g,&box,SEGMENTATION,false,12000,(SceneClock){0}) && gfxPresent(&g));
    assert(r.buffers[r.back].pixels[WIDTH*600] == 0xff111820);
    checkMaskBars(r.buffers[r.back].pixels,(uint16_t[AI_CLASSES]){0});
    puts("@INFO Segmentation class counts, palette, top-ten bars, mask scale, six traces and frame release passed\r");
}

static void predictionScores(void)
{
    float rows[YOLO_ROWS][5] = {{0}}, classes[YOLO_ROWS] = {0};
    YoloOverlay overlay;
    unsigned ids[TOP_CLASSES];
    for (unsigned i = 0; i < YOLO_ROWS; ++i) {
        rows[i][2] = 100;
        rows[i][3] = 100;
        rows[i][4] = 0.01f;
        classes[i] = 5;
    }
    rows[0][4] = 0.125f;
    rows[1][4] = 0.49f;
    rows[2][4] = 0.50f;
    classes[2] = 2;
    /* The final row still competes for first place after 16 boxes. */
    rows[YOLO_ROWS-1][4] = 0.75f;
    classes[YOLO_ROWS-1] = 79;
    assert(decodeDetections(&rows[0][0],classes,&overlay) == YOLO_ROWS);
    assert(overlay.count == MAX_BOXES && overlay.boxes[0].category == 79);
    assert(topClasses(overlay.scores,YOLO_CLASSES,ids) == 3 && ids[0] == 79 && ids[1] == 2 && ids[2] == 5);
    assert(overlay.scores[5] == 4900 && overlay.scores[2] == 5000);
    assert(visibleBoxes(&overlay,50) == 2 && visibleBoxes(&overlay,20) == 3);
    assert(visibleBoxes(&overlay,1) == MAX_BOXES && !visibleBoxes(&overlay,100));
    memset(rows,0,sizeof(rows));
    assert(!decodeDetections(&rows[0][0],classes,&overlay));
    assert(!topClasses(overlay.scores,YOLO_CLASSES,ids));
    for (unsigned i = 0; i < YOLO_CLASSES; ++i) overlay.scores[i] = i/2+100;
    assert(topClasses(overlay.scores,YOLO_CLASSES,ids) == TOP_CLASSES);
    for (unsigned i = 0; i < TOP_CLASSES; ++i) assert(ids[i] == 78-2*(i/2)+i%2);
    puts("@INFO YOLO per-frame maxima, top-ten ranking, ties and independent box threshold passed\r");
}

/* Render the actual SDK detection with simulated secondary scores and CPU
 * samples. Composite the top left like the hardware video plane. */
static void yoloLayout(const char *image, const char *previewPath, Detection elephant)
{
    enum { W = WIDTH/2, H = HEIGHT/2 };
    static uint8_t tensor[3][YOLO_INPUT][YOLO_INPUT];
    FILE *file = fopen(image,"rb");
    assert(file && fread(tensor,1,sizeof(tensor),file) == sizeof(tensor) && !fclose(file));
    FrameHandle h = frameBegin(&box.frames,AI_IMAGE,(FrameInfo){W,H,W*4,ARGB8888,0,0});
    YoloOverlay *overlay = &box.result.overlay[h.slot];
    box.result.results[h.slot].scene = YOLO;
    *overlay = (YoloOverlay){.count=1,.boxes={elephant}};
    unsigned categories[] = {20,0,2,9,16,3,35,1,17,24,44};
    unsigned scores[] = {elephant.score,5000,4923,3630,2000,1999,1053,746,404,100,100};
    for (unsigned i = 0; i < 11; ++i) overlay->scores[categories[i]] = scores[i];
    uint32_t *rgb = (uint32_t *)framePixels(h);
    for (int y = 0; y < H; ++y)
        for (int x = 0; x < W; ++x) {
            int sy = y*YOLO_HEIGHT/H, sx = x*YOLO_INPUT/W;
            rgb[y*W+x] = 0xff000000U | (tensor[2][sy][sx]<<16) |
                         (tensor[1][sy][sx]<<8) | tensor[0][sy][sx];
        }
    assert(framePublishCpu(&box.frames,h,125,458));
    for (unsigned i = 0; i <= 50; ++i) {
        box.ai.sample[(i+1)&1] = (AiSample){.id=125,.fps10=300,.prepUs=11000+400*sin(i),
                                           .inferenceUs=7400+160*cos(i)};
        box.ai.count = i+1;
        box.graphics.renderUs = 8600+650*cos(i*0.3);
        CpuSample cpu = {i*200000,200000,192000,0,0};
        cpuPublish(&box.cpu[CPU_WKUP],cpu);
        cpu.idle = 140000+6000*sin(i);
        cpuPublish(&box.cpu[CPU_MCU],cpu);
        cpu.idle = 85000+4000*cos(i);
        cpuPublish(&box.ai.cpu,cpu);
        r.back = i%3;
        gfxBegin(&g,submit,NULL);
        assert(drawScene(&g,&box,YOLO,!i,i*200,(SceneClock){0}) && gfxPresent(&g));
    }
    const uint32_t *surface = r.buffers[r.back].pixels;
    for (unsigned i = 0; i < 10; ++i) {
        unsigned color = i < 2 ? 0xff4de391 : i < 5 ? 0xffff9f43 : 0xffff6066;
        const uint32_t *bar = surface+(130+41*i)*WIDTH+W+212;
        unsigned width = (600*scores[i]+5000)/10000;
        assert(bar[0] == color && bar[width-1] == color && bar[width] != color);
    }
    file = fopen(previewPath,"wb");
    assert(file);
    fprintf(file,"P6\n%d %d\n255\n",WIDTH,HEIGHT);
    for (unsigned y = 0; y < HEIGHT; ++y)
        for (unsigned x = 0; x < WIDTH; ++x) {
            uint32_t p = surface[y*WIDTH+x];
            if (x < W && y < H) {
                assert(!p);
                p = rgb[y*W+x];
            } else assert(p>>24 == 255);
            fputc(p>>16,file);
            fputc(p>>8,file);
            fputc(p,file);
        }
    assert(!ferror(file) && !fclose(file));
}

static void yolo(const char *path, const char *image, const char *previewPath)
{
    assert(checkPreview());
    float output[YOLO_ROWS*6];
    FILE *file = fopen(path,"rb");
    assert(file && fread(output,1,sizeof(output),file) == sizeof(output) && !fclose(file));
    AiSample *sample = &box.ai.sample[1];
    *sample = (AiSample){.id=123,.timestamp=456};
    float *classes = output+5*YOLO_ROWS;
    FrameInfo format = {WIDTH/2,HEIGHT/2,WIDTH*2,ARGB8888,0,0};
    FrameHandle h = frameBegin(&box.frames,AI_IMAGE,format);
    YoloOverlay *overlay = &box.result.overlay[h.slot];
    box.result.results[h.slot].scene = YOLO;
    sample->detections = decodeDetections(output,classes,overlay);
    assert(visibleBoxes(overlay,50) == 1 && elephantMatch(overlay->boxes));
    Detection elephant = overlay->boxes[0];
    static uint8_t bars[WIDTH*HEIGHT*3/2];
    nv12Pattern(bars,false);
    yoloPreview((uint32_t *)framePixels(h),bars,WIDTH);
    assert(framePublishCpu(&box.frames,h,123,456));
    box.ai.state = AI_RUN;
    box.ai.model = YOLO;
    box.ai.count = 1;
    gfxBegin(&g,submit,NULL);
    assert(drawScene(&g,&box,YOLO,true,0,(SceneClock){0}));
    bool labeled = false;
    for (unsigned i = 0; i < g.batch.commands; ++i) {
        Command *cmd = &g.batch.cmd[i];
        if (cmd->op == TEXT && !strcmp(cmd->text,"elephant 95.85%")) labeled = true;
    }
    assert(labeled && gfxPresent(&g));
    assert(r.video.w == WIDTH/2 && r.video.h == HEIGHT/2);
    assert(!r.sample.indexed && r.sample.imageId == 123 && r.sample.captureTime == 456);
    const uint32_t *surface = r.buffers[r.back].pixels;
    assert(!surface[250*WIDTH+75] && surface[790*WIDTH+75] != 0xffffffff);
    assert(surface[790*WIDTH+15] == 0xffffffff && surface[790*WIDTH+940] == 0xff000000);
    assert(surface[130*WIDTH+1200] == 0xff4de391);
    assert(!box.frames.bank[AI_IMAGE].slots[h.slot].refs[SUBMISSION]);
    /* A threshold change on the very same frame hides just the box. */
    box.result.boxPercent = 100;
    gfxBegin(&g,submit,NULL);
    assert(drawScene(&g,&box,YOLO,false,100,(SceneClock){0}) && gfxPresent(&g));
    assert(surface[790*WIDTH+75] == 0xffffffff && surface[130*WIDTH+1200] == 0xff4de391);
    box.result.boxPercent = 50;
    FrameHandle next = frameBegin(&box.frames,AI_IMAGE,format);
    memcpy(framePixels(next),framePixels(h),frameBytes(format));
    box.result.overlay[next.slot] = (YoloOverlay){0};
    box.result.results[next.slot].scene = YOLO;
    assert(framePublishCpu(&box.frames,next,124,457));
    gfxBegin(&g,submit,NULL);
    assert(drawScene(&g,&box,YOLO,false,10000,(SceneClock){0}) && gfxPresent(&g));
    assert(surface[790*WIDTH+75] == 0xffffffff && surface[130*WIDTH+1200] == 0xff000000);
    assert(r.sample.imageId == 124 && r.sample.captureTime == 457);
    yoloLayout(image,previewPath,elephant);
    frameUnpublish(&box.frames,AI_IMAGE);
    YoloOverlay decoded;
    /* Reject NaNs, low scores, unknown classes and padding-only boxes. */
    memset(output+5,0,(YOLO_ROWS-1)*5*sizeof(float));
    output[4] = NAN;
    assert(!decodeDetections(output,classes,&decoded));
    output[4] = 0.009f;
    assert(!decodeDetections(output,classes,&decoded));
    output[4] = 0.49999f;
    assert(decodeDetections(output,classes,&decoded) == 1 && decoded.scores[20] == 4999);
    assert(!visibleBoxes(&decoded,50));
    output[4] = 0.5f;
    classes[0] = 80;
    assert(!decodeDetections(output,classes,&decoded));
    classes[0] = 0;
    output[1] = 300;
    output[3] = 350;
    assert(!decodeDetections(output,classes,&decoded));
    output[0] = output[1] = -10;
    output[2] = 416;
    assert(decodeDetections(output,classes,&decoded) == 1);
    Detection d = decoded.boxes[0];
    assert(!d.left && !d.top && d.right == WIDTH-1 && d.bottom == HEIGHT-1);
    puts("@INFO YOLOX elephant, confidence, clipping, overlay and empty frame passed\r");
}

int main(int argc, char **argv)
{
    assert(argc == 6);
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
    segmentation(argv[2]);
    predictionScores();
    yolo(argv[3],argv[4],argv[5]);
}
