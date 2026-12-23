#include "graphics.h"
#include <string.h>

void gfxBegin(Graphics *g, BatchSink submit, void *context)
{
    g->batch.commands = g->batch.points = 0;
    g->batch.flags = BEGIN_FRAME;
    g->submit = submit;
    g->context = context;
    g->frames = NULL;
    g->overlay = false;
}

static void releaseImages(Graphics *g)
{
    if (!g->frames) return;
    for (unsigned i = 0; i < g->batch.commands; ++i) {
        const Command *cmd = &g->batch.cmd[i];
        if (gfxBorrowsImage(cmd)) frameRelease(g->frames,cmd->image.frame,SUBMISSION);
    }
    g->frames = NULL;
}

void gfxAbort(Graphics *g)
{
    releaseImages(g);
    g->submit = NULL;
}

static bool append(Graphics *g, Command cmd, const Point *points)
{
    Batch *b = &g->batch;
    if (!g->submit || !gfxValidCanvas(cmd.canvas))
        return false;
    if (b->commands == MAX_COMMANDS || b->points + cmd.count > MAX_POINTS) {
        bool ok = g->submit(g->context, b);
        releaseImages(g);
        if (!ok) {
            g->submit = NULL;
            return false;
        }
        b->flags = b->commands = b->points = 0;
    }
    cmd.first = b->points;
    b->cmd[b->commands++] = cmd;
    if (cmd.count)
        memcpy(b->point + b->points, points, cmd.count * sizeof(Point));
    b->points += cmd.count;
    return true;
}

bool gfxDrawFrame(Graphics *g, Canvas c, FrameStore *frames, ImageDraw d)
{
    const FrameInfo *f = frameInfo(frames,d.frame);
    if (!f || (g->frames && g->frames != frames) || !d.dest.w || !d.dest.h ||
        d.crop.x < 0 || d.crop.y < 0 || !d.crop.w || !d.crop.h ||
        d.crop.x+d.crop.w > f->width || d.crop.y+d.crop.h > f->height ||
        (d.flags & ~IMAGE_FLAGS) || !frameRetain(frames,d.frame,SUBMISSION))
        return false;
    if (!append(g,(Command){.op=IMAGE,.canvas=c,.image=d},NULL)) {
        frameRelease(frames,d.frame,SUBMISSION);
        return false;
    }
    g->frames = frames;
    return true;
}

bool gfxCameraView(Graphics *g, Canvas c)
{
    if (!(g->batch.flags & BEGIN_FRAME) || g->batch.commands || c.surface != SCREEN ||
        c.w < WIDTH/2 || c.h < HEIGHT/2 ||
        !append(g,(Command){.op=CAMERA_VIEW,.canvas=c},NULL)) return false;
    g->overlay = true;
    return true;
}

bool gfxCameraFrame(Graphics *g, Canvas viewport, FrameStore *frames, FrameHandle source)
{
    const FrameInfo *f = frameInfo(frames,source);
    if (!f || f->format != NV12 || f->width != WIDTH || f->height != HEIGHT ||
        f->stride != WIDTH || !frameRetain(frames,source,SUBMISSION)) return false;
    if (!gfxCameraView(g,viewport)) {
        frameRelease(frames,source,SUBMISSION);
        return false;
    }
    g->frames = frames;
    g->batch.cmd[0].image.frame = source;
    return true;
}

bool gfxClear(Graphics *g, Canvas c, uint32_t rgb)
{
    return append(g, (Command){.op=CLEAR, .canvas=c, .rgb=rgb}, NULL);
}

bool gfxCache(Graphics *g, Canvas c)
{
    return c.surface == SCREEN && append(g, (Command){.op=CACHE, .canvas=c}, NULL);
}

bool gfxBlit(Graphics *g, Canvas dst, Canvas src)
{
    return dst.surface == SCREEN && src.surface == OFFSCREEN && gfxValidCanvas(src) &&
           append(g, (Command){.op=BLIT, .canvas=dst, .source=src}, NULL);
}

bool gfxLine(Graphics *g, Canvas c, Point a, Point b, uint32_t rgb, unsigned width)
{
    return width && width <= 8 &&
           append(g, (Command){.op=LINE, .canvas=c, .rgb=rgb, .size=width, .count=2},
                  (Point[]){a, b});
}

bool gfxPolyline(Graphics *g, Canvas c, const Point *p, size_t count,
                 uint32_t rgb, unsigned width)
{
    if (!p || count < 2 || !width || width > 8)
        return false;
    while (count > 1) {
        unsigned n = count > MAX_POINTS ? MAX_POINTS : count;
        if (!append(g, (Command){.op=POLYLINE, .canvas=c, .rgb=rgb, .size=width, .count=n}, p))
            return false;
        p += n-1;
        count -= n-1;
    }
    return true;
}

bool gfxText(Graphics *g, Canvas c, Point at, const char *text,
             unsigned font, unsigned align, uint32_t rgb)
{
    Command cmd = {.op=TEXT, .canvas=c, .size=font, .align=align, .count=1, .rgb=rgb};
    if (font >= FONT_COUNT || align > VERTICAL || !text || strlen(text) >= sizeof(cmd.text))
        return false;
    for (const char *s = text; *s; ++s)
        if (*s < 32 || *s > 126)
            return false;
    strcpy(cmd.text, text);
    return append(g, cmd, &at);
}

bool gfxPresent(Graphics *g)
{
    g->batch.flags |= END_FRAME;
    bool ok = g->submit && g->submit(g->context, &g->batch);
    gfxAbort(g);
    return ok;
}
