#pragma once

#include "graphics.h"

enum { MAX_AXES = 12, MAX_SERIES = 4 };

typedef struct {
    float min, max;                 /* data units, including on log axes */
    bool manual, log, ready;
} Axis;

typedef struct {
    const float *x, *y;
    size_t count;
    uint32_t rgb;
    const char *name;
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
