#pragma once

/* Axis-aligned strokes have integer centers. Odd widths cover whole pixels,
 * even widths have two half-covered edges. The final point belongs to the
 * next segment except at the end of a path. */
static void axial(Brush *t, Point a, Point b, const Command *c, bool final)
{
    bool vertical = a.x == b.x && a.y != b.y;
    int x = vertical ? a.y : a.x, end = vertical ? b.y : b.x;
    int center = vertical ? a.x : a.y;
    if (!final) {
        if (x == end) return;
        end += end > x ? -1 : 1;
    }
    int lo = x < end ? x : end, hi = x < end ? end : x;
    int extent = vertical ? t->clip.h : t->clip.w;
    int limit = vertical ? t->clip.w : t->clip.h;
    int original = hi-lo+1;
    if (lo < 0) lo = 0;
    if (hi >= extent) hi = extent-1;
    int half = c->size/2;
    for (int d = -half; d <= half; ++d) {
        int cross = center+d;
        if (hi < lo || (unsigned)cross >= (unsigned)limit) {
            if (t->counts) t->counts[CLIPPED] += original;
            continue;
        }
        int n = hi-lo+1;
        if (t->counts) t->counts[CLIPPED] += original-n;
        unsigned alpha = !(c->size & 1) && abs(d) == half ? 128 : 255;
        unsigned pos = (t->clip.y + (vertical ? lo : cross))*WIDTH +
                       t->clip.x + (vertical ? cross : lo);
        if (!vertical) {
            markRow(t,pos,n);
            if (alpha == 255) {
                fillPixels(t->pixels+pos,n,c->rgb);
                if (t->counts) t->counts[OPAQUE] += n;
                continue;
            }
        }
        for (int i = 0; i < n; ++i, pos += vertical ? WIDTH : 1) {
            if (vertical && t->dirty) markPixel(t,pos);
            shade(t,pos,c->rgb,alpha);
        }
    }
}

typedef struct {
    unsigned length, delta, step, remainder;
    int radius;
} Slope;

/* One cross section through a stroke. Endpoints use Q8 coverage; only
 * those edges need to read the destination for alpha blending. */
static inline void slice(Brush *t, bool steep, int x, int mid, int radius,
                         const Command *c, bool inside)
{
    int lo = ((mid-radius) >> 8) + 1, hi = (mid+radius-1) >> 8;
    if (!inside) {
        int limit = steep ? t->clip.w : t->clip.h;
        int count = hi-lo+1;
        if ((unsigned)x >= (unsigned)(steep ? t->clip.h : t->clip.w) ||
            hi < 0 || lo >= limit) {
            if (t->counts) t->counts[CLIPPED] += count;
            return;
        }
        if (lo < 0) lo = 0;
        if (hi >= limit) hi = limit-1;
        if (t->counts) t->counts[CLIPPED] += count-(hi-lo+1);
    }
    unsigned step = steep ? 1 : WIDTH;
    unsigned pos = (t->clip.y + (steep ? x : lo))*WIDTH + t->clip.x + (steep ? lo : x);
    if (t->dirty) {
        markPixel(t,pos);
        /* Even the widest stroke crosses at most one span boundary. */
        if (steep && pos/SPAN_PIXELS != (pos+hi-lo)/SPAN_PIXELS)
            markPixel(t,pos+hi-lo);
    }
    shade(t,pos,c->rgb,radius-abs(mid-lo*256));
    if (lo == hi) return;

    /* Narrow traces have at most three fully covered interior pixels. */
    int body = hi-lo-1;
    if (body) {
        if (t->counts) t->counts[OPAQUE] += body;
        if (steep && c->size > 3) {
            fillPixels(t->pixels+pos+1,body,c->rgb);
            pos += body;
        } else {
            for (int i = 0; i < body; ++i) {
                pos += step;
                if (!steep && t->dirty) markPixel(t,pos);
                t->pixels[pos] = c->rgb;
            }
        }
    }
    pos += step;
    if (!steep && t->dirty) markPixel(t,pos);
    shade(t,pos,c->rgb,radius-abs(mid-hi*256));
}

static void fixedStroke(Brush *t, Point a, Point b, const Command *c, bool final, Slope *s)
{
    bool steep = abs(b.y-a.y) > abs(b.x-a.x);
    int x = steep ? a.y : a.x, y = steep ? a.x : a.y;
    int dx = (steep ? b.y : b.x)-x, dy = (steep ? b.x : b.y)-y;
    int length = abs(dx), limit = (steep ? t->clip.h : t->clip.w)-1;
    int first = dx < 0 ? x-limit : -x;
    int last = dx < 0 ? x : limit-x;
    if (first < 0 || t->counts) first = 0;
    int end = final ? length : length-1;
    if (last > end || t->counts) last = end;
    if (first > last) return;

    /* A quotient and carried remainder give exact Q8 interpolation, with
     * no accumulated rounding drift. Both absolute deltas fit in 16 bits. */
    unsigned delta = abs(dy);
    if (s->length != (unsigned)length || s->delta != delta) {
        s->length = length;
        s->delta = delta;
        s->step = (delta*256)/s->length;
        s->remainder = delta*256 - s->step*s->length;
        unsigned index = s->step + (2*s->remainder >= s->length);
        s->radius = radiusTable[c->size-1][index];
    }
    unsigned error = 0, distance = 0;
    if (first) {
        /* first and remainder are both <= 65535. Skip the clipped prefix
         * in the same phase as if we had walked it from the endpoint. */
        error = (unsigned)first*s->remainder;
        unsigned carry = error/s->length;
        distance = first*s->step + carry;
        error -= carry*s->length;
    }
    int direction = dy < 0 ? -1 : 1;
    int mid = y*256 + direction*(int)distance;
    int increment = direction*(int)s->step;
    int margin = s->radius >> 8;
    int cross = steep ? t->clip.w : t->clip.h;
    bool inside = !t->counts && y >= margin && y+dy >= margin &&
                  y+margin < cross && y+dy+margin < cross;
    x += dx < 0 ? -first : first;
    for (int i = first; i <= last; ++i, x += dx < 0 ? -1 : 1) {
        slice(t,steep,x,mid,s->radius,c,inside);
        mid += increment;
        error += s->remainder;
        if (error >= s->length) {
            error -= s->length;
            mid += direction;
        }
    }
}

static void polyline(Brush *t, const Point *p, const Command *c)
{
    if (t->counts && c->op == POLYLINE) ++t->counts[PATHS];
    Slope slope = {0};
    Point a = p[0];
    for (unsigned j = 1; j < c->count; ++j) {
        Point b = p[j];
        bool final = j+1 == c->count;
        if (t->counts) {
            ++t->counts[SEGMENTS];
            ++t->counts[a.y == b.y ? HORIZONTAL : a.x == b.x ? VERTICALS : DIAGONAL];
        }
        if (a.x == b.x || a.y == b.y)
            axial(t,a,b,c,final);
        else
            fixedStroke(t,a,b,c,final,&slope);
        a = b;
    }
}
