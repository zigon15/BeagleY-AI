/* Host-only reference: original floating-point strokes and a full
 * background copy. No dirty tracking or production span logic. */
#include "render.h"
#include "font.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    Canvas clip;
    uint32_t *pixels;
} Brush;

static bool valid(const Batch *f)
{
    if (f->commands > MAX_COMMANDS || f->points > MAX_POINTS ||
        (f->flags & ~(BEGIN_FRAME | END_FRAME)))
        return false;
    for (unsigned i = 0; i < f->commands; ++i) {
        const Command *cmd = &f->cmd[i];
        if (cmd->first + cmd->count > f->points || cmd->op > BLIT || !gfxValidCanvas(cmd->canvas))
            return false;
        if (cmd->op >= CLEAR) {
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

static inline void pixel(Brush *t, int x, int y, uint32_t rgb, unsigned alpha)
{
    if ((unsigned)x >= (unsigned)t->clip.w || (unsigned)y >= (unsigned)t->clip.h || !alpha)
        return;
    unsigned n = (y + t->clip.y) * WIDTH + x + t->clip.x;
    if (alpha < 255) {
        uint32_t old = t->pixels[n], rb = 0xff00ff, g = 0x00ff00;
        unsigned inv = 256 - alpha;
        rgb = ((((old & rb)*inv + (rgb & rb)*alpha) >> 8) & rb) |
              ((((old & g)*inv + (rgb & g)*alpha) >> 8) & g);
    }
    t->pixels[n] = rgb;
}

/* Walk along the major axis and integrate coverage across the stroke.
 * The slope correction keeps steep sections as wide as horizontal ones. */
static void stroke(Brush *t, Point a, Point b, const Command *c, bool final)
{
    bool steep = abs(b.y-a.y) > abs(b.x-a.x);
    int x = steep ? a.y : a.x, y = steep ? a.x : a.y;
    int dx = (steep ? b.y : b.x) - x, dy = (steep ? b.x : b.y) - y;
    int length = abs(dx);
    float slope = length ? (float)dy / length : 0;
    int radius = (int)(128 * c->size * sqrtf(1 + slope*slope)) + 128;
    /* Skip out-of-view steps without changing the slope at the clip edge. */
    int limit = (steep ? t->clip.h : t->clip.w) - 1;
    int first = dx < 0 ? x-limit : -x;
    int last = dx < 0 ? x : limit-x;
    if (first < 0) first = 0;
    /* The next segment covers a shared vertex. Blending it twice produces
     * visible dots along nearly horizontal or vertical traces. */
    int end = final ? length : length-1;
    if (last > end) last = end;
    x += dx < 0 ? -first : first;
    for (int i = first; i <= last; ++i, x += dx < 0 ? -1 : 1) {
        int mid = y * 256 + (int)(i * slope * 256);
        for (int j = (mid-radius)/256; j <= (mid+radius)/256; ++j) {
            int alpha = radius - abs(j*256 - mid);
            if (alpha > 0)
                pixel(t, steep ? j : x, steep ? x : j, c->rgb, alpha);
        }
    }
}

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
            memcpy(r->background + n, dst, c.w*sizeof(*dst));
            continue;
        }
        if (cmd->op == CLEAR) {
            for (int x = 0; x < c.w; ++x)
                dst[x] = cmd->rgb;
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

void referenceInit(Renderer *r, Surface front, Surface back, Surface third,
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

bool referenceBatch(Renderer *r, const Batch *f)
{
    if (!!(f->flags & BEGIN_FRAME) == r->open || !valid(f))
        return false;
    Target *back = &r->buffers[r->back];
    if (!r->open)
        memcpy(back->pixels, r->background, sizeof(Surface));
    for (unsigned i = 0; i < f->commands; ++i) {
        const Command cmd = f->cmd[i];
        bool screen = cmd.canvas.surface == SCREEN;
        Brush t = {cmd.canvas, screen ? back->pixels : r->offscreen};
        const Point *p = &f->point[cmd.first];
        if (cmd.op >= CLEAR)
            rectangle(r, &t, &cmd);
        else if (cmd.op == TEXT)
            label(&t, *p, &cmd);
        else
            for (unsigned j = 1; j < cmd.count; ++j)
                stroke(&t, p[j-1], p[j], &cmd, j+1 == cmd.count);
    }
    r->open = !(f->flags & END_FRAME);
    return true;
}
