#include "plot.h"
#include "metrics.h"
#include <math.h>
#include <stdio.h>
#include <string.h>

enum { GRID = 0x27292d, EDGE = 0x757a81, MUTED = 0xb3b9c1, WHITE = 0xeeeeee };

Figure plotFigure(Canvas canvas)
{
    return (Figure){.canvas = canvas};
}

bool plotResize(Figure *fig, Canvas canvas)
{
    if (!gfxValidCanvas(canvas))
        return false;
    fig->canvas = canvas;
    return true;
}

static Axes *newAxes(Figure *fig)
{
    if (fig->count >= MAX_AXES)
        return NULL;
    Axes *a = &fig->axes[fig->count++];
    *a = (Axes){.grid=true, .dirty=true};
    return a;
}

Axes *plotAxesRect(Figure *fig, float left, float top, float width, float height)
{
    if (!(left >= 0 && top >= 0 && width > 0 && height > 0 &&
          left+width <= 1.000001f && top+height <= 1.000001f))
        return NULL;
    Axes *a = newAxes(fig);
    if (a) {
        a->left = left;
        a->top = top;
        a->width = width;
        a->height = height;
    }
    return a;
}

Axes *plotSubplot(Figure *fig, unsigned rows, unsigned cols, unsigned index)
{
    if (!rows || !cols || !index || (index-1)/cols >= rows)
        return NULL;
    return plotAxesRect(fig, (float)((index-1)%cols)/cols, (float)((index-1)/cols)/rows,
                        1.0f/cols, 1.0f/rows);
}

Axes *plotTwinY(Figure *fig, Axes *primary)
{
    if (!primary || primary->primary || primary->twin)
        return NULL;
    for (unsigned i = 0; i < fig->count; ++i) {
        if (primary == &fig->axes[i]) {
            Axes *t = newAxes(fig);
            if (t) {
                primary->twin = t;
                t->primary = primary;
            }
            return t;
        }
    }
    return NULL;
}

static Axes *base(Axes *a) { return a->primary ? a->primary : a; }

void plotInvalidate(Axes *a) { base(a)->dirty = true; }
void plotTitle(Axes *a, const char *s) { base(a)->title = s; plotInvalidate(a); }
void plotXLabel(Axes *a, const char *s) { base(a)->xlabel = s; plotInvalidate(a); }
void plotYLabel(Axes *a, const char *s) { a->ylabel = s; plotInvalidate(a); }
void plotGrid(Axes *a, bool enabled) { base(a)->grid = enabled; plotInvalidate(a); }
void plotBackground(Axes *a, uint32_t rgb)
{
    base(a)->background = rgb & 0xffffff;
    plotInvalidate(a);
}

/* Use dark ink on light panels. A secondary Y axis shares the panel. */
static bool lightPanel(const Axes *a)
{
    uint32_t rgb = (a->primary ? a->primary : a)->background;
    return 299*(rgb>>16) + 587*((rgb>>8)&255) + 114*(rgb&255) >= 128000;
}
void plotHysteresis(Axes *a, bool enabled) { a->hysteresis = enabled; }

bool plotLine(Axes *a, const float *x, const float *y, size_t count, uint32_t rgb, const char *name)
{
    if (!a || !y || count < 2 || a->count >= MAX_SERIES)
        return false;
    a->series[a->count++] = (Series){.x=x,.y=y,.count=count,.rgb=rgb,.name=name,.style=PLOT_LINE};
    plotInvalidate(a);
    return true;
}

bool plotSetData(Axes *a, unsigned index, const float *x, const float *y, size_t count)
{
    if (!a || index >= a->count || (!y && count))
        return false;
    Series *s = &a->series[index];
    if (s->style == PLOT_LINE ? count < 2 : (!s->workspace || x || count > UINT32_MAX))
        return false;
    s->x = x;
    s->y = y;
    s->count = count;
    return true;
}

bool plotHistogramBins(Axes *a, const uint32_t *bins, size_t n, float low, float high,
                       uint32_t rgb, const char *name)
{
    if (!a || a->count >= MAX_SERIES || !bins || !n || n > SIZE_MAX/sizeof(*bins) ||
        !isfinite(high-low) || !(high > low) || (base(a)->x.log && low <= 0))
        return false;
    a->series[a->count++] = (Series){.bins=bins,.binCount=n,.low=low,.high=high,
                                     .rgb=rgb,.name=name,.style=PLOT_BARS};
    plotInvalidate(a);
    return true;
}

bool plotHistogram(Axes *a, const float *values, size_t count, uint32_t *workspace,
                   size_t n, float low, float high, uint32_t rgb, const char *name)
{
    if ((!values && count) || count > UINT32_MAX ||
        !plotHistogramBins(a,workspace,n,low,high,rgb,name)) return false;
    Series *s = &a->series[a->count-1];
    s->workspace = workspace;
    s->y = values;
    s->count = count;
    return true;
}

bool plotHistogramStyle(Axes *a, unsigned index, enum PlotStyle style)
{
    if (!a || index >= a->count || !a->series[index].bins ||
        (style != PLOT_BARS && style != PLOT_STEP)) return false;
    a->series[index].style = style;
    return true;
}

static void binSamples(const Series *s)
{
    memset(s->workspace,0,s->binCount*sizeof(*s->workspace));
    double scale = s->binCount / ((double)s->high - s->low);
    for (size_t i = 0; i < s->count; ++i) {
        float value = s->y[i];
        if (!(value >= s->low && value <= s->high)) continue;
        size_t bin = (size_t)(((double)value-s->low)*scale);
        ++s->workspace[bin < s->binCount ? bin : s->binCount-1];
    }
}

static bool limits(Axes *a, Axis *axis, float lo, float hi)
{
    if (!isfinite(lo) || !isfinite(hi) || lo >= hi || (axis->log && lo <= 0))
        return false;
    *axis = (Axis){lo, hi, true, axis->log, true};
    plotInvalidate(a);
    return true;
}

bool plotXLim(Axes *a, float lo, float hi) { return limits(a, &base(a)->x, lo, hi); }
bool plotYLim(Axes *a, float lo, float hi) { return limits(a, &a->y, lo, hi); }

static bool logarithmic(Axes *a, Axis *axis, bool enabled)
{
    if (enabled && axis->manual && axis->min <= 0)
        return false;
    axis->log = enabled;
    axis->ready = axis->manual;
    plotInvalidate(a);
    return true;
}

bool plotXLog(Axes *a, bool enabled)
{
    if (enabled)
        for (Axes *p = base(a); p; p = p->twin)
            for (unsigned i = 0; i < p->count; ++i)
                if (p->series[i].bins && p->series[i].low <= 0) return false;
    return logarithmic(a, &base(a)->x, enabled);
}
bool plotYLog(Axes *a, bool enabled) { return logarithmic(a, &a->y, enabled); }

void plotAutoScale(Axes *a, bool enabled)
{
    if (!a->primary)
        a->x.manual = !enabled && a->x.ready;
    a->y.manual = !enabled && a->y.ready;
    plotInvalidate(a);
}

typedef struct { float lo, hi; } Range;

static bool sample(const Series *s, size_t i, const Axes *a, float *x, float *y)
{
    *x = s->x ? s->x[i] : (float)i;
    *y = s->y[i];
    const Axis *horizontal = a->primary ? &a->primary->x : &a->x;
    return isfinite(*x) && isfinite(*y) && (!horizontal->log || *x > 0) &&
           (!a->y.log || *y > 0);
}

static float niceStep(float raw)
{
    float unit = powf(10, floorf(log10f(raw)));
    float n = raw/unit;
    return unit * (n <= 1 ? 1 : n <= 2 ? 2 : n <= 5 ? 5 : 10);
}

static float domain(const Axis *a, float value) { return a->log ? log10f(value) : value; }
static float data(const Axis *a, float value) { return a->log ? powf(10, value) : value; }

static bool fit(Axis *axis, Range r, bool hold)
{
    if (axis->manual || (axis->ready && r.lo > r.hi))
        return false;
    if (r.lo > r.hi)
        r = axis->log ? (Range){1,10} : (Range){0,1};
    float lo = domain(axis, r.lo), hi = domain(axis, r.hi);
    if (lo == hi) {
        float pad = axis->log ? 0.5f : lo == 0 ? 1 : fabsf(lo)*0.1f;
        lo -= pad;
        hi += pad;
    }
    if (hold && axis->ready && r.lo >= axis->min && r.hi <= axis->max &&
        hi-lo >= 0.4f*(domain(axis,axis->max)-domain(axis,axis->min)))
        return false;
    float step = axis->log ? 1 : niceStep((hi-lo)/6);
    float lower = data(axis, floorf(lo/step)*step);
    float upper = data(axis, ceilf(hi/step)*step);
    if (!isfinite(lower) || (axis->log && lower <= 0)) lower = r.lo;
    if (!isfinite(upper)) upper = r.hi;
    if (axis->ready && axis->min == lower && axis->max == upper)
        return false;
    axis->min = lower;
    axis->max = upper;
    axis->ready = true;
    return true;
}

/* Twins contribute to a common horizontal domain, with separate Y ranges. */
static void autoscale(Axes *a)
{
    Range xr = {INFINITY, -INFINITY};
    for (Axes *p = a; p; p = p->twin) {
        if (a->x.manual && p->y.manual)
            continue;
        Range yr = {INFINITY, -INFINITY};
        for (unsigned j = 0; j < p->count; ++j) {
            const Series *s = &p->series[j];
            if (s->bins) {
                if (s->low < xr.lo) xr.lo = s->low;
                if (s->high > xr.hi) xr.hi = s->high;
                if (p->y.manual) continue;
                float baseline = p->y.log ? 1 : 0;
                if (yr.lo > baseline) yr.lo = baseline;
                if (yr.hi < 1) yr.hi = 1;
                for (size_t i = 0; i < s->binCount; ++i)
                    if (s->bins[i] > yr.hi) yr.hi = s->bins[i];
                continue;
            }
            for (size_t i = 0; i < s->count; ++i) {
                float x, y;
                if (!sample(s, i, p, &x, &y))
                    continue;
                if (x < xr.lo) xr.lo = x;
                if (x > xr.hi) xr.hi = x;
                if (y < yr.lo) yr.lo = y;
                if (y > yr.hi) yr.hi = y;
            }
        }
        if (fit(&p->y, yr, p->hysteresis))
            a->dirty = true;
    }
    if (fit(&a->x, xr, a->hysteresis))
        a->dirty = true;
}

typedef struct { const Axis *axis; float origin, scale; } Transform;

static Transform transform(const Axis *axis, int size)
{
    float origin = domain(axis, axis->min);
    float delta = domain(axis, axis->max) - origin;
    return (Transform){axis, origin, delta > 0 ? (size-1)/delta : 0};
}

static int project(Transform t, float value)
{
    float px = (domain(t.axis, value) - t.origin) * t.scale;
    /* Leave room for flipping Y. Off-canvas endpoints still define segments
     * which may cross the viewport. The renderer clips their coverage. */
    if (px < -30000) return -30000;
    if (px > 30000) return 30000;
    return isfinite(px) ? (int)lroundf(px) : 0;
}

static int textWidth(unsigned font, const char *s)
{
    int w = 0;
    if (s)
        for (; *s; ++s) {
            if (*s < 32 || *s > 126) return WIDTH+1;
            w += advance[font][*s-32];
        }
    return w;
}

enum { MAX_TICKS = 12 };
typedef struct {
    int count, widest;
    float value[MAX_TICKS];
    char label[MAX_TICKS][20];
} Ticks;

static Ticks ticks(const Axis *axis, int divisions, unsigned font)
{
    Ticks t = {0};
    float lo = domain(axis, axis->min), hi = domain(axis, axis->max);
    if (divisions < 2) divisions = 2;
    if (divisions >= MAX_TICKS) divisions = MAX_TICKS-1;
    float step = niceStep((hi-lo)/divisions);
    if (axis->log && hi-lo >= 1 && step < 1)
        step = 1;
    if (!(step > 0 && isfinite(step)))
        return t;
    float first = ceilf(lo/step - 0.00001f);
    int decimals = step < 1 ? (int)ceilf(-log10f(step)) : 0;
    for (int i = 0; i < MAX_TICKS; ++i) {
        float v = (first+i)*step;
        if (v > hi+step*0.00001f) break;
        float n = data(axis, v);
        if (!isfinite(n)) continue;
        if (n == 0) n = 0; /* suppress negative zero */
        char *label = t.label[t.count];
        if (axis->log && n >= 1000 && n < 1000000)
            snprintf(label, sizeof(t.label[0]), "%.4gk", (double)n/1000);
        else if (axis->log || decimals > 5 || fabsf(n) >= 100000)
            snprintf(label, sizeof(t.label[0]), "%.4g", (double)n);
        else
            snprintf(label, sizeof(t.label[0]), "%.*f", decimals, (double)n);
        int width = textWidth(font, label);
        if (width > t.widest) t.widest = width;
        t.value[t.count++] = n;
    }
    return t;
}

static bool rule(Graphics *g, Canvas c, int x, int y, int u, int v, unsigned rgb)
{
    return gfxLine(g, c, (Point){x,y}, (Point){u,v}, rgb, 1);
}

static bool text(Graphics *g, Canvas c, int x, int y, const char *s,
                 unsigned font, unsigned align, unsigned rgb)
{
    return !s || !*s || strlen(s) >= TEXT_BYTES ||
           gfxText(g, c, (Point){x,y}, s, font, align, rgb);
}

static bool heading(Graphics *g, Canvas c, const Axes *a, int left, int right,
                    int baseline, unsigned font)
{
    unsigned title = font+2;
    int room = right-left;
    unsigned ink = lightPanel(a) ? 0x17191c : WHITE;
    while (title && textWidth(title, a->title) > room)
        --title;
    int used = textWidth(title, a->title);
    if (used <= room && !text(g, c, left, baseline, a->title, title, LEFT, ink))
        return false;

    /* Reserve legend space using the same glyph advances as the MCU. */
    int h = height[font], legend = 0;
    for (const Axes *p = a; p; p = p->twin)
        for (unsigned i = 0; i < p->count; ++i) {
            const char *name = p->series[i].name;
            if (name && *name)
                legend += 3*h + textWidth(font, name);
        }
    if (used + legend > room)
        return true;
    int x = right - legend;
    for (const Axes *p = a; p; p = p->twin)
        for (unsigned i = 0; i < p->count; ++i) {
            const Series *s = &p->series[i];
            if (!s->name || !*s->name) continue;
            int y = baseline - h/3;
            if (!gfxLine(g, c, (Point){x+h,y}, (Point){x+5*h/2,y}, s->rgb, h >= 22 ? 3 : 2) ||
                !text(g, c, x+3*h, baseline, s->name, font, LEFT, ink))
                return false;
            x += 3*h + textWidth(font, s->name);
        }
    return true;
}

static bool vertical(Graphics *g, Canvas c, Axes *a, Ticks *t, unsigned font,
                     int left, int right, int top, int bottom, bool labels)
{
    int h = height[font], side = a->primary ? 1 : -1;
    int x = side == 1 ? right : left;
    bool light = lightPanel(a);
    unsigned color = (a->primary || a->twin) && a->count ? a->series[0].rgb : light ? 0x42474e : MUTED;
    Transform map = transform(&a->y, bottom-top+1);
    for (int i = 0; i < t->count; ++i) {
        int y = bottom - project(map, t->value[i]);
        unsigned grid = light ? 0xd7dadd : GRID;
        if (t->value[i] == 0) grid = light ? 0xadb2b8 : 0x41454a;
        if (!a->primary && a->grid && !rule(g,c,left,y,right,y,grid))
            return false;
        if (!rule(g,c,x,y,x+side*h/4,y,EDGE) ||
            !text(g,c,x+side*h/2,y+h/3,t->label[i],font,side == 1 ? LEFT : RIGHT,color))
            return false;
    }
    int labelX = side == 1 ? c.w - h : h + h/2;
    return !labels || textWidth(font+1,a->ylabel) > bottom-top ||
           text(g,c,labelX,(top+bottom)/2,a->ylabel,font+1,VERTICAL,color);
}

static unsigned fontFor(Canvas c)
{
    if (c.w >= 1250 && c.h >= 690) return FONT26;
    if (c.w >= 740 && c.h >= 430) return FONT22;
    if (c.w >= 520 && c.h >= 310) return FONT18;
    return FONT14;
}

static bool plotFill(Graphics *g, Canvas c, uint32_t rgb)
{
    if (g->overlay && c.surface == SCREEN) rgb |= 0xff000000U;
    return gfxClear(g,c,rgb);
}

static bool decorate(Graphics *g, Canvas c, Axes *a)
{
    unsigned font = fontFor(c);
    int h = height[font];
    bool labels = c.w >= 310 && c.h >= 185;
    bool header = c.w >= 230 && c.h >= 145;
    Ticks xt = ticks(&a->x, c.w/(5*h), font);
    Ticks yt = ticks(&a->y, c.h/(4*h), font);
    Ticks twin = {0};
    if (a->twin)
        twin = ticks(&a->twin->y, c.h/(4*h), font);
    int left = h + yt.widest + (labels && a->ylabel ? 2*h : 0);
    int right = c.w - h - xt.widest/2;
    if (a->twin)
        right -= twin.widest + (labels && a->twin->ylabel ? 2*h : 0);
    int top = header ? 3*h : h;
    int bottom = c.h - 2*h - (labels && a->xlabel ? 3*h/2 : 0);
    unsigned muted = lightPanel(a) ? 0x42474e : MUTED;
    unsigned grid = lightPanel(a) ? 0xd7dadd : GRID;
    if (!plotFill(g,c,a->background))
        return false;
    a->plot = c;
    /* Tiny viewports become sparklines, retaining the full data range. */
    if (c.w >= 160 && c.h >= 100 && right-left >= c.w/3 && bottom-top >= 3*h) {
        a->plot = (Canvas){c.x+left, c.y+top, right-left+1, bottom-top+1, c.surface};
        if (header && !heading(g,c,a,left,right,2*h,font))
            return false;
        Transform map = transform(&a->x, right-left+1);
        int end = -1;
        for (int i = 0; i < xt.count; ++i) {
            int x = left + project(map, xt.value[i]);
            int w = textWidth(font,xt.label[i]);
            if (x-w/2 < end || x+(w+1)/2 >= c.w) continue;
            if ((a->grid && !rule(g,c,x,top,x,bottom,grid)) ||
                !rule(g,c,x,bottom,x,bottom+h/4,EDGE) ||
                !text(g,c,x,bottom+5*h/4,xt.label[i],font,CENTER,muted))
                return false;
            end = x + w/2 + h/2;
        }
        if (!vertical(g,c,a,&yt,font,left,right,top,bottom,labels) ||
            (a->twin && !vertical(g,c,a->twin,&twin,font,left,right,top,bottom,labels)) ||
            !rule(g,c,left,top,right,top,EDGE) || !rule(g,c,left,bottom,right,bottom,EDGE) ||
            !rule(g,c,left,top,left,bottom,EDGE) || !rule(g,c,right,top,right,bottom,EDGE))
            return false;
        if (labels && textWidth(font+1,a->xlabel) <= right-left &&
            !text(g,c,(left+right)/2,c.h-h*2/3,a->xlabel,font+1,CENTER,muted))
            return false;
    }
    if (a->twin)
        a->twin->plot = a->plot;
    return c.surface == OFFSCREEN || gfxCache(g,c);
}

/* Bound scratch usage even for long input arrays. Carry the last vertex
 * across chunks and break the path entirely at non-finite samples. */
typedef struct {
    Graphics *g;
    Canvas c;
    unsigned rgb, width, n;
    Point points[128];
} Path;

static bool flush(Path *p)
{
    bool ok = p->n < 2 || gfxPolyline(p->g,p->c,p->points,p->n,p->rgb,p->width);
    p->n = 0;
    return ok;
}

static bool vertex(Path *p, Point v)
{
    if (p->n == sizeof(p->points)/sizeof(p->points[0])) {
        Point last = p->points[p->n-1];
        if (!flush(p)) return false;
        p->points[p->n++] = last;
    }
    p->points[p->n++] = v;
    return true;
}

/* Keep the two extrema of each run in a pixel column in sample order. This
 * preserves narrow spikes and also works for traces moving right to left. */
typedef struct { int x, low, high; bool highFirst; } Column;

static bool emit(Path *p, Column col)
{
    int first = col.highFirst ? col.high : col.low;
    int last = col.highFirst ? col.low : col.high;
    return vertex(p,(Point){col.x,first}) &&
           (first == last || vertex(p,(Point){col.x,last}));
}

static bool trace(Graphics *g, Axes *a, const Series *s, unsigned width)
{
    Canvas c = a->plot;
    Transform horizontal = transform(&base(a)->x,c.w);
    Transform verticalMap = transform(&a->y,c.h);
    Path path = {.g=g, .c=c, .rgb=s->rgb, .width=width};
    Column column = {0};
    bool pending = false;
    for (size_t i = 0; i < s->count; ++i) {
        float x, y;
        if (!sample(s,i,a,&x,&y)) {
            if ((pending && !emit(&path,column)) || !flush(&path))
                return false;
            pending = false;
            continue;
        }
        int u = project(horizontal,x), v = c.h-1-project(verticalMap,y);
        if (!pending || column.x != u) {
            if (pending && !emit(&path,column))
                return false;
            column = (Column){u,v,v,false};
            pending = true;
        } else if (v < column.low) {
            column.low = v;
            column.highFirst = true;
        } else if (v > column.high) {
            column.high = v;
            column.highFirst = false;
        }
    }
    return (!pending || emit(&path,column)) && flush(&path);
}

static bool histogram(Graphics *g, Axes *a, const Series *s, unsigned width)
{
    Canvas c = a->plot;
    Transform x = transform(&base(a)->x,c.w), y = transform(&a->y,c.h);
    int bottom = a->y.log ? c.h-1 : c.h-1-project(y,0);
    int left = project(x,s->low), last = bottom;
    float dx = (s->high-s->low)/s->binCount;
    Path path = {.g=g,.c=c,.rgb=s->rgb,.width=width};
    for (size_t i = 0; i < s->binCount; ++i) {
        float edge = i+1 == s->binCount ? s->high : s->low+(i+1)*dx;
        int right = project(x,edge);
        int top = s->bins[i] ? c.h-1-project(y,s->bins[i]) : bottom;
        if (s->style == PLOT_STEP) {
            /* Join horizontal runs, including consecutive empty bins. */
            if (top != last) {
                if (!vertex(&path,(Point){left,last}) || !vertex(&path,(Point){left,top}))
                    return false;
                last = top;
            }
        } else if (s->bins[i] && right >= 0 && left < c.w && bottom >= 0 && top < c.h) {
            int start = left < 0 ? 0 : left;
            int end = right > left ? right : left+1;
            if (end > c.w || (i+1 == s->binCount && end == c.w-1)) end = c.w;
            int y0 = top < 0 ? 0 : top, y1 = bottom >= c.h ? c.h-1 : bottom;
            if (end > start && y1 >= y0) {
                Canvas bar = {c.x+start,c.y+y0,end-start,y1-y0+1,c.surface};
                if (!plotFill(g,bar,s->rgb)) return false;
            }
        }
        left = right;
    }
    if (s->style != PLOT_STEP || !path.n) return true;
    if (last != bottom && (!vertex(&path,(Point){left,last}) ||
                           !vertex(&path,(Point){left,bottom}))) return false;
    return flush(&path);
}

static Canvas cell(Canvas c, Axes *a)
{
    int x = lroundf(a->left*c.w), y = lroundf(a->top*c.h);
    int width = lroundf((a->left+a->width)*c.w) - x;
    int heightPx = lroundf((a->top+a->height)*c.h) - y;
    return (Canvas){c.x+x, c.y+y, width, heightPx, c.surface};
}

static bool erase(Graphics *g, Canvas c)
{
    return gfxClear(g,c,0) && (c.surface == OFFSCREEN || gfxCache(g,c));
}

bool plotRender(Graphics *g, Figure *fig)
{
    Canvas c = fig->canvas, old = fig->previous;
    if (!gfxValidCanvas(c) || !fig->count)
        return false;
    bool moved = c.x != old.x || c.y != old.y || c.w != old.w || c.h != old.h ||
                 c.surface != old.surface;
    if (moved && ((old.w && !erase(g,old)) || !erase(g,c)))
        return false;
    /* Finish all background changes before drawing any live data. */
    for (unsigned i = 0; i < fig->count; ++i) {
        Axes *a = &fig->axes[i];
        if (a->primary) continue;
        for (Axes *p = a; p; p = p->twin)
            for (unsigned j = 0; j < p->count; ++j)
                if (p->series[j].workspace) binSamples(&p->series[j]);
        autoscale(a);
        Canvas panel = cell(c,a);
        if (!gfxValidCanvas(panel))
            return false;
        if (a->dirty || moved || c.surface == OFFSCREEN) {
            if (!decorate(g,panel,a))
                return false;
            a->dirty = false;
        }
    }
    fig->previous = c;
    for (unsigned i = 0; i < fig->count; ++i) {
        Axes *a = &fig->axes[i];
        unsigned width = a->plot.w >= 1200 ? 3 : a->plot.w >= 260 ? 2 : 1;
        for (unsigned j = 0; j < a->count; ++j) {
            const Series *s = &a->series[j];
            if (s->bins ? !histogram(g,a,s,width) : !trace(g,a,s,width)) return false;
        }
    }
    return true;
}
