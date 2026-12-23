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
        (f->flags & ~(BEGIN_FRAME | END_FRAME | RESET_TARGETS)) ||
        ((f->flags & RESET_TARGETS) && !(f->flags & BEGIN_FRAME)))
        return false;
    for (unsigned i = 0; i < f->commands; ++i) {
        const Command *cmd = &f->cmd[i];
        if (cmd->first + cmd->count > f->points || cmd->op > CAMERA_VIEW || !gfxValidCanvas(cmd->canvas))
            return false;
        if (cmd->op == CAMERA_VIEW) {
            if (cmd->count || i || !(f->flags & BEGIN_FRAME) || cmd->canvas.surface != SCREEN ||
                cmd->canvas.w < WIDTH/2 || cmd->canvas.h < HEIGHT/2)
                return false;
            if (gfxBorrowsImage(cmd)) {
                FrameHandle h = cmd->image.frame;
                const FrameInfo *info = frameInfo(r->frames,h);
                if (!r->bindCapture || !info || info->format != NV12 ||
                    !r->frames->bank[h.bank].slots[h.slot].refs[SUBMISSION]) return false;
            }
        } else if (cmd->op == IMAGE) {
            const ImageDraw *d = &cmd->image;
            const FrameInfo *info = frameInfo(r->frames,d->frame);
            if (!info || !r->frames->bank[d->frame.bank].slots[d->frame.slot].refs[SUBMISSION] ||
                cmd->count || !d->dest.w || !d->dest.h ||
                !d->crop.w || !d->crop.h || d->crop.x < 0 || d->crop.y < 0 ||
                d->crop.x+d->crop.w > info->width || d->crop.y+d->crop.h > info->height ||
                (d->flags & ~IMAGE_FLAGS))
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

static bool finishCopy(Renderer *r)
{
    if (!r->pending.w) return true;
    uint32_t start = r->timer ? r->timer() : 0;
    if (dmaDrain(r->dma,50000) != DMA_DONE) {
        r->copyFailed = true;
        return false;
    }
    r->pending = (Canvas){0};
    if (r->timer) r->sample.ticks[DMA_WAIT] += r->timer()-start;
    return true;
}

/* At most one rectangle in flight per renderer. Never cross a batch
 * acknowledgement: the producer can then safely release all image loans. */
static bool bulk(Renderer *r, Brush *t, Canvas c, const uint8_t *src,
                 size_t bytes, unsigned stride, uint32_t color, bool deviceSource)
{
    DmaQueue *q = r->dma;
    if (!q || !q->backend.start || q->policy == TRANSFER_CPU || r->pending.w ||
        ((c.x | c.w) & (SPAN_PIXELS-1)) ||
        (q->policy == TRANSFER_AUTO && (uint32_t)c.w*c.h*4 < q->threshold)) return false;
    uint32_t offset = c.y*WIDTH+c.x;
    DmaTransfer tr = {t->pixels+offset,src,sizeof(Surface)-offset*4,bytes,
                      c.w*4,c.h,WIDTH*4,stride,!src,color,deviceSource};
    DmaFence fence;
    DmaResult status = dmaSubmit(q,&tr,&fence);
    if (status == DMA_FAULT) {
        r->copyFailed = true;
        return true;
    }
    if (status != DMA_PENDING && status != DMA_DONE) return false;
    if (status == DMA_PENDING) {
        r->pending = c;
        if (deviceSource) ++r->imageCopies;
    }
    for (int y = 0; y < c.h; ++y) markRow(t,offset+y*WIDTH,c.w);
    if (t->counts && deviceSource) t->counts[OPAQUE] += c.w*c.h;
    return true;
}

static void rectangle(Renderer *r, Brush *t, const Command *cmd)
{
    Canvas c = cmd->canvas;
    if (cmd->op == CLEAR && bulk(r,t,c,NULL,0,0,cmd->rgb,false)) return;
    if (cmd->op == BLIT && cmd->source.w == c.w && cmd->source.h == c.h) {
        unsigned pos = cmd->source.y*WIDTH+cmd->source.x;
        if (bulk(r,t,c,(const uint8_t *)(r->offscreen+pos),sizeof(Surface)-pos*4,WIDTH*4,0,false))
            return;
    }
    unsigned offset = c.y*WIDTH+c.x;
    bool cached = cmd->op == CACHE &&
        backgroundTransfer(r,r->background+offset,t->pixels+offset,c.w,c.h,WIDTH,0);
    if (r->copyFailed) return;
    for (int y = 0; y < c.h; ++y) {
        unsigned n = (c.y+y)*WIDTH + c.x;
        uint32_t *dst = t->pixels + n;
        if (cmd->op == CACHE) {
            unsigned first = n/SPAN_PIXELS, last = (n+c.w-1)/SPAN_PIXELS;
            if (!cached) memcpy(r->background + n, dst, c.w*sizeof(*dst));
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
    r->directScale = DEFAULT_DIRECT_SCALE;
    memset(background, 0, sizeof(Surface));
    memset(offscreen, 0, sizeof(Surface));
}

static bool bindImage(Renderer *r, const Batch *f)
{
    if (!r->directScale || !r->bind) return false;
    if (!(f->flags & BEGIN_FRAME) || !(f->flags & END_FRAME) || f->commands < 2 ||
        f->cmd[0].op != CAMERA_VIEW || gfxBorrowsImage(&f->cmd[0]) || f->cmd[1].op != IMAGE) return false;
    const Command *cmd = &f->cmd[1];
    ImageDraw d = cmd->image;
    if (cmd->canvas.surface != SCREEN || cmd->canvas.w != WIDTH || cmd->canvas.h != HEIGHT ||
        d.dest.x || d.dest.y || d.dest.w != WIDTH || d.dest.h != HEIGHT ||
        d.crop.x || d.crop.y || d.crop.w != WIDTH/2 || d.crop.h != HEIGHT/2 ||
        d.flags != OPAQUE_IMAGE || d.opacity != 255) return false;
    for (unsigned i = 2; i < f->commands; ++i)
        if (f->cmd[i].op > CLEAR) return false;
    return r->bind(r->back,d.frame);
}

static void restoreTransparent(Target *back)
{
    if (!back->overlayOnly) {
        memset(back->pixels,0,sizeof(Surface));
    } else {
        for (unsigned i = 0; i < DIRTY_WORDS; ++i) {
            uint32_t bits = back->dirty[i];
            while (bits) {
                unsigned span = i*32+__builtin_ctz(bits);
                memset(back->pixels+span*SPAN_PIXELS,0,SPAN_PIXELS*sizeof(uint32_t));
                bits &= bits-1;
            }
        }
    }
    memset(back->dirty,0,sizeof(back->dirty));
    back->initialized = false;
}

bool renderBatch(Renderer *r, const Batch *f)
{
    if (!!(f->flags & BEGIN_FRAME) == r->open || !valid(r,f))
        return false;
    Target *back = &r->buffers[r->back];
    if (f->flags & RESET_TARGETS) {
        /* A queued or scanned-out surface is immutable. Invalidate metadata
         * now; rebuild each surface only after its next acquisition. */
        for (unsigned i = 0; i < SCANOUT_BUFFERS; ++i) {
            Target *t = &r->buffers[i];
            t->initialized = t->overlayOnly = false;
            t->intactRows = 0;
            t->panel = (FrameHandle){0};
        }
    }
    bool bound = bindImage(r,f);
    bool panel = !r->open && panelFirst(f,r->frames);
    bool mask = panel && (f->cmd[1].image.flags & INDEX_MAP);
    if (!r->open) {
        r->video = (Canvas){0};
        r->imageOnly = bound && f->commands == 2;
        uint32_t start = r->timer ? r->timer() : 0;
        if (r->sample.diagnostics)
            memset(&r->stats,0,sizeof(r->stats));
        if (panel && f->cmd[1].canvas.w == WIDTH)
            memset(back->dirty,0,sizeof(back->dirty));
        else if (panel) keepPanel(back);
        if (!mask || !back->initialized || back->mapTop != (unsigned)f->cmd[1].canvas.y)
            back->intactRows = 0;
        if (!panel || mask) back->panel = (FrameHandle){0};
        if (bound) restoreTransparent(back);
        else restore(r,back);
        if (r->copyFailed) return false;
        back->overlayOnly = bound;
        if (r->timer)
            r->sample.ticks[RESTORE] += r->timer() - start;
    }
    for (unsigned i = 0; i < f->commands; ++i) {
        Command cmd = f->cmd[i];
        if (cmd.op == CAMERA_VIEW) {
            if (gfxBorrowsImage(&cmd) && !r->bindCapture(r->back,cmd.image.frame)) return false;
            r->sample.paired = gfxBorrowsImage(&cmd);
            r->video = bound ? gfxCanvas(0,0,WIDTH,HEIGHT) : cmd.canvas;
            continue;
        }
        bool screen = cmd.canvas.surface == SCREEN;
        Canvas a = r->pending, b = cmd.canvas;
        /* Offscreen commands may modify the source of a pending blit. */
        if (a.w && (a.surface != b.surface || !screen ||
            (b.x < a.x+a.w && a.x < b.x+b.w && b.y < a.y+a.h && a.y < b.y+b.h)))
            if (!finishCopy(r)) return false;
        if (screen && b.x < WIDTH/2 && b.y+b.h > HEIGHT/2 && !(panel && i == 1))
            back->panel = (FrameHandle){0};
        if (back->intactRows && screen && (!back->mapTop || cmd.canvas.x < WIDTH/2) &&
            (unsigned)(cmd.canvas.y+cmd.canvas.h) > back->mapTop && !(mask && i == 1)) {
            unsigned row = (unsigned)cmd.canvas.y > back->mapTop ? cmd.canvas.y-back->mapTop : 0;
            if (row < back->intactRows) back->intactRows = row;
        }
        Brush t = {cmd.canvas, screen ? back->pixels : r->offscreen, screen ? back->dirty : NULL,
                   r->sample.diagnostics ? r->stats.value : NULL, screen && r->video.w};
        if (t.alpha && cmd.op < CLEAR) cmd.rgb |= 0xff000000u;
        const Point *p = f->point+cmd.first;
        uint32_t start = r->timer ? r->timer() : 0;
        if (cmd.op == IMAGE) {
            if (cmd.image.flags & OPAQUE_IMAGE) {
                const FrameInfo *info = frameInfo(r->frames,cmd.image.frame);
                r->sample.captureTime = info->timestamp;
                r->sample.indexed = !!(cmd.image.flags & INDEX_MAP);
                r->sample.imageId = info->id;
                r->sample.imageGeneration = cmd.image.frame.generation;
            }
            if (bound && i == 1) continue;
            if (mask && i == 1) drawMask(&t,back,&cmd.image,r->frames);
            else if (panel && i == 1 && back->panel.generation == cmd.image.frame.generation &&
                     back->panel.bank == cmd.image.frame.bank) {
                ++r->reused;
                for (unsigned y = HEIGHT/2; y < HEIGHT; ++y) markRow(&t,y*WIDTH,WIDTH/2);
            } else {
                const FrameInfo *info = frameInfo(r->frames,cmd.image.frame);
                ImageDraw d = cmd.image;
                bool direct = d.flags == OPAQUE_IMAGE && d.opacity == 255 &&
                              info->format == ARGB8888 && t.alpha && !d.dest.x && !d.dest.y &&
                              d.dest.w == b.w && d.dest.h == b.h && d.crop.w == b.w && d.crop.h == b.h;
                unsigned pos = d.crop.y*info->stride+d.crop.x*4;
                if (!direct || !bulk(r,&t,b,framePixels(d.frame)+pos,frameBytes(*info)-pos,
                                     info->stride,0,true))
                    drawImage(&t,&d,r->frames);
                if (panel && i == 1) back->panel = d.frame;
            }
        } else if (cmd.op >= CLEAR)
            rectangle(r, &t, &cmd);
        else if (cmd.op == TEXT)
            label(&t, *p, &cmd);
        else
            polyline(&t,p,&cmd);
        if (r->copyFailed) return false;
        if (r->timer) {
            unsigned stage = cmd.op >= CLEAR ? RECTANGLES : cmd.op == TEXT ? GLYPHS : STROKES;
            if (cmd.op == IMAGE) stage = cmd.image.dest.w == cmd.image.crop.w &&
                cmd.image.dest.h == cmd.image.crop.h ? IMAGE_COPY : IMAGE_SCALE;
            r->sample.ticks[stage] += r->timer() - start;
        }
    }
    if (!finishCopy(r)) return false;
    r->open = !(f->flags & END_FRAME);
    return true;
}
