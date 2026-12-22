#include "graphics.h"
#include <string.h>

void gfxBegin(Graphics *g, BatchSink submit, void *context)
{
    g->batch.commands = g->batch.points = 0;
    g->batch.flags = BEGIN_FRAME;
    g->submit = submit;
    g->context = context;
}

static bool append(Graphics *g, Command cmd, const Point *points)
{
    Batch *b = &g->batch;
    if (!g->submit || !gfxValidCanvas(cmd.canvas))
        return false;
    if (b->commands == MAX_COMMANDS || b->points + cmd.count > MAX_POINTS) {
        if (!g->submit(g->context, b))
            return false;
        b->flags = b->commands = b->points = 0;
    }
    cmd.first = b->points;
    b->cmd[b->commands++] = cmd;
    if (cmd.count)
        memcpy(b->point + b->points, points, cmd.count * sizeof(Point));
    b->points += cmd.count;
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
    g->submit = NULL;
    return ok;
}
