#pragma once

#include "graphics.h"

enum { MAX_AXES = 12, MAX_SERIES = 4 };

typedef struct {
    float min, max;                 /* data units, including on log axes */
    bool manual, log, ready;
} Axis;

enum PlotStyle { PLOT_LINE, PLOT_BARS, PLOT_STEP };

typedef struct {
    const float *x, *y;
    size_t count;
    uint32_t rgb;
    const char *name;
    enum PlotStyle style;
    const uint32_t *bins;
    uint32_t *workspace;
    size_t binCount;
    float low, high;
} Series;

typedef struct Axes Axes;
struct Axes {
    float left, top, width, height; /* normalized figure coordinates */
    Axis x, y;
    Axes *primary, *twin;
    const char *title, *xlabel, *ylabel;
    uint32_t background;
    bool grid, dirty, hysteresis;
    unsigned count;
    Series series[MAX_SERIES];
    Canvas plot;                    /* computed data viewport */
};

/* Keep the figure at a stable address once axes have been added. Strings and
 * sample arrays are borrowed; the application can update samples in place. */
typedef struct {
    Canvas canvas, previous;
    unsigned count;
    Axes axes[MAX_AXES];
} Figure;

Figure plotFigure(Canvas canvas);
bool plotResize(Figure *fig, Canvas canvas);
Axes *plotAxesRect(Figure *fig, float left, float top, float width, float height);
Axes *plotSubplot(Figure *fig, unsigned rows, unsigned cols, unsigned index); /* one-based */
Axes *plotTwinY(Figure *fig, Axes *primary);
bool plotLine(Axes *ax, const float *x, const float *y, size_t count, uint32_t rgb,
              const char *name);   /* x == NULL uses sample indices */
bool plotSetData(Axes *ax, unsigned index, const float *x, const float *y, size_t count);
/* Equal-width bins cover [low, high], including high in the last bin.
 * All arrays are borrowed. For raw samples supply a separate writable
 * binCount-element workspace per series. It is rebuilt on each render;
 * plotSetData with x == NULL can replace the samples. Precomputed counts
 * can instead be updated in place. Histograms default to filled bars. */
bool plotHistogram(Axes *ax, const float *samples, size_t count, uint32_t *workspace,
                   size_t binCount, float low, float high, uint32_t rgb, const char *name);
bool plotHistogramBins(Axes *ax, const uint32_t *bins, size_t binCount, float low, float high,
                       uint32_t rgb, const char *name);
bool plotHistogramStyle(Axes *ax, unsigned index, enum PlotStyle style);
void plotTitle(Axes *ax, const char *title);
void plotXLabel(Axes *ax, const char *label);
void plotYLabel(Axes *ax, const char *label);
void plotGrid(Axes *ax, bool enable);
void plotBackground(Axes *ax, uint32_t rgb);
bool plotXLim(Axes *ax, float min, float max);
bool plotYLim(Axes *ax, float min, float max);
bool plotXLog(Axes *ax, bool enable);
bool plotYLog(Axes *ax, bool enable);
void plotAutoScale(Axes *ax, bool enable);
void plotHysteresis(Axes *ax, bool enable);
void plotInvalidate(Axes *ax);
bool plotRender(Graphics *g, Figure *fig);
