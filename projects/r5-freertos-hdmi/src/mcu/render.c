#include "render.h"
#include "font.h"
#include <stdlib.h>
#include <string.h>
#include "spans.h"
#include "coverage.h"

typedef struct {
    Canvas clip;
    uint32_t *pixels, *dirty;
    uint32_t *counts;
    bool alpha;
} Brush;

static bool valid(const Renderer *r, const Batch *f)
{
    if (f->commands > MAX_COMMANDS || f->points > MAX_POINTS ||
        (f->flags & ~(BEGIN_FRAME | END_FRAME)))
        return false;
    for (unsigned i = 0; i < f->commands; ++i) {
        const Command *cmd = &f->cmd[i];
        if (cmd->first + cmd->count > f->points || cmd->op > CAMERA_VIEW || !gfxValidCanvas(cmd->canvas))
            return false;
        if (cmd->op == CAMERA_VIEW) {
            if (cmd->count || i || !(f->flags & BEGIN_FRAME) || cmd->canvas.surface != SCREEN ||
                cmd->canvas.w < WIDTH/2 || cmd->canvas.h < HEIGHT/2)
                return false;
        } else if (cmd->op == IMAGE) {
            const ImageDraw *d = &cmd->image;
            const FrameInfo *info = frameInfo(r->frames,d->frame);
            if (!info || !r->frames->bank[d->frame.bank].slots[d->frame.slot].refs[SUBMISSION] ||
                cmd->count || !d->dest.w || !d->dest.h ||
                !d->crop.w || !d->crop.h || d->crop.x < 0 || d->crop.y < 0 ||
                d->crop.x+d->crop.w > info->width || d->crop.y+d->crop.h > info->height ||
                (d->flags & ~(FLIP_X|FLIP_Y|FIT)))
                return false;
        } else if (cmd->op >= CLEAR) {
            if (cmd->count || (cmd->op != CLEAR && cmd->canvas.surface != SCREEN) ||
                (cmd->op == BLIT && (cmd->source.surface != OFFSCREEN || !gfxValidCanvas(cmd->source))))
                return false;
        } else if (cmd->op == TEXT) {
            if (cmd->count != 1 || cmd->size >= FONT_COUNT || cmd->align > VERTICAL ||
                !memchr(cmd->text, 0, sizeof(cmd->text)))
                return false;
            for (const char *s = cmd->text; *s; ++s)
                if (*s < 32 || *s > 126)
                    return false;
        } else if (!cmd->size || cmd->size > 8 || cmd->count < 2 ||
                   (cmd->op == LINE && cmd->count != 2)) {
            return false;
        }
    }
    return true;
}

static inline __attribute__((always_inline)) void markPixel(Brush *t, unsigned n)
{
    unsigned span = n / SPAN_PIXELS;
    t->dirty[span >> 5] |= 1u << (span & 31);
}

static inline void markRow(Brush *t, unsigned n, unsigned width)
{
    if (!t->dirty) return;
    markRange(t->dirty,n/SPAN_PIXELS,(n+width-1)/SPAN_PIXELS);
}

static inline void shade(Brush *t, unsigned n, uint32_t rgb, unsigned alpha)
{
    if (t->counts)
        ++t->counts[alpha < 255 ? BLENDED : OPAQUE];
    if (alpha < 255) {
        uint32_t old = t->pixels[n], rb = 0xff00ff, g = 0x00ff00;
        unsigned inv = 256 - alpha;
        rgb = ((((old & rb)*inv + (rgb & rb)*alpha) >> 8) & rb) |
               ((((old & g)*inv + (rgb & g)*alpha) >> 8) & g);
        if (t->alpha) rgb |= (alpha+(((old>>24)*inv)>>8))<<24;
    } else if (t->alpha) {
        rgb |= 0xff000000u;
    }
    t->pixels[n] = rgb;
}

static inline void pixel(Brush *t, int x, int y, uint32_t rgb, unsigned alpha)
{
    if (!alpha) return;
    if ((unsigned)x >= (unsigned)t->clip.w || (unsigned)y >= (unsigned)t->clip.h) {
        if (t->counts) ++t->counts[CLIPPED];
        return;
    }
    unsigned n = (y + t->clip.y) * WIDTH + x + t->clip.x;
    if (t->dirty) markPixel(t,n);
    shade(t,n,rgb,alpha);
}

#include "strokes.h"
#include "images.h"

static void label(Brush *t, Point at, const Command *c)
{
    const struct Glyph *font = glyph[c->size];
    int width = 0;
    for (const char *s = c->text; *s; ++s)
        width += font[*s-32].advance;
    int pen = c->align == LEFT ? 0 : c->align == RIGHT ? -width : -width/2;
    for (const char *s = c->text; *s; ++s) {
        const struct Glyph *g = &font[*s-32];
        for (int row = 0; row < g->h; ++row)
            for (int col = 0; col < g->w; ++col) {
                int x = pen + g->x + col, y = g->y + row;
                bool rotate = c->align == VERTICAL;
                pixel(t, at.x + (rotate ? y : x), at.y + (rotate ? -x : y),
                      c->rgb, coverage[g->offset + row*g->w + col]);
            }
        pen += g->advance;
    }
}

static void rectangle(Renderer *r, Brush *t, const Command *cmd)
{
    Canvas c = cmd->canvas;
    for (int y = 0; y < c.h; ++y) {
        unsigned n = (c.y+y)*WIDTH + c.x;
        uint32_t *dst = t->pixels + n;
        if (cmd->op == CACHE) {
            unsigned first = n/SPAN_PIXELS, last = (n+c.w-1)/SPAN_PIXELS;
            memcpy(r->background + n, dst, c.w*sizeof(*dst));
            classify(r,n,c.w);
            /* Only change metadata for the other surfaces. They may still
             * be scanned out or queued, and might be reused in any order. */
            for (unsigned i = 0; i < SCANOUT_BUFFERS; ++i)
                if (i != r->back)
                    markRange(r->buffers[i].dirty,first,last);
            continue;
        }
        markRow(t,n,c.w);
        if (cmd->op == CLEAR) {
            fillPixels(dst,c.w,cmd->rgb);
        } else {
            Canvas s = cmd->source;
            const uint32_t *row = r->offscreen + (s.y+y*s.h/c.h)*WIDTH + s.x;
            if (s.w == c.w)
                memcpy(dst, row, c.w*sizeof(*dst));
            else
                for (int x = 0; x < c.w; ++x)
                    dst[x] = row[x*s.w/c.w];
        }
    }
}

void renderInit(Renderer *r, Surface front, Surface back, Surface third,
                Surface background, Surface offscreen)
{
    memset(r, 0, sizeof(*r));
    r->buffers[0].pixels = front;
    r->buffers[1].pixels = back;
    r->buffers[2].pixels = third;
    r->background = background;
    r->offscreen = offscreen;
    r->back = 1;
    memset(background, 0, sizeof(Surface));
    memset(offscreen, 0, sizeof(Surface));
}

bool renderBatch(Renderer *r, const Batch *f)
{
    if (!!(f->flags & BEGIN_FRAME) == r->open || !valid(r,f))
        return false;
    Target *back = &r->buffers[r->back];
    if (!r->open) {
        r->video = (Canvas){0};
        uint32_t start = r->timer ? r->timer() : 0;
        if (r->sample.diagnostics)
            memset(&r->stats,0,sizeof(r->stats));
        restore(r,back);
        if (r->timer)
            r->sample.ticks[RESTORE] += r->timer() - start;
    }
    for (unsigned i = 0; i < f->commands; ++i) {
        Command cmd = f->cmd[i];
        if (cmd.op == CAMERA_VIEW) {
            r->video = cmd.canvas;
            continue;
        }
        bool screen = cmd.canvas.surface == SCREEN;
        Brush t = {cmd.canvas, screen ? back->pixels : r->offscreen, screen ? back->dirty : NULL,
                   r->sample.diagnostics ? r->stats.value : NULL, screen && r->video.w};
        if (t.alpha && cmd.op < CLEAR) cmd.rgb |= 0xff000000u;
        const Point *p = f->point+cmd.first;
        uint32_t start = r->timer ? r->timer() : 0;
        if (cmd.op == IMAGE)
            drawImage(&t,&cmd.image,r->frames);
        else if (cmd.op >= CLEAR)
            rectangle(r, &t, &cmd);
        else if (cmd.op == TEXT)
            label(&t, *p, &cmd);
        else
            polyline(&t,p,&cmd);
        if (r->timer) {
            unsigned stage = cmd.op >= CLEAR ? RECTANGLES : cmd.op == TEXT ? GLYPHS : STROKES;
            r->sample.ticks[stage] += r->timer() - start;
        }
    }
    r->open = !(f->flags & END_FRAME);
    return true;
}
