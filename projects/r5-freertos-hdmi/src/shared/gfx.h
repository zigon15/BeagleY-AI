#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "frame.h"

enum { WIDTH = 1920, HEIGHT = 1080, MAX_COMMANDS = 96, MAX_POINTS = 4096, TEXT_BYTES = 48 };
enum { LINE, POLYLINE, TEXT, CLEAR, CACHE, BLIT, IMAGE, CAMERA_VIEW };
enum { FLIP_X = 1, FLIP_Y = 2, FIT = 4 };
typedef struct { int16_t x, y; uint16_t w, h; } ImageRect;
typedef struct {
    FrameHandle frame;
    ImageRect crop, dest;
    uint8_t flags, opacity;
} ImageDraw;
enum { LEFT, CENTER, RIGHT, VERTICAL };
enum { FONT14, FONT18, FONT22, FONT26, FONT32, FONT40, FONT52, FONT_COUNT };
enum { SCREEN, OFFSCREEN };
enum { BEGIN_FRAME = 1, END_FRAME = 2, BATCH_SLOTS = 2 };
enum { SCANOUT_BUFFERS = 3 };
enum PresentMode { PRESENT_FIFO, PRESENT_MAILBOX };

/* Leave room for the scanned frame, one rendering and one being prepared.
 * After submitting N, wait for N-1 to retire before sampling N+1. The
 * first two frames prime the pipeline, even if the counter wraps. */
static inline uint32_t fifoFence(uint32_t submittedFrames)
{
    return submittedFrames - 1U;
}

static inline bool sequenceReached(uint32_t current, uint32_t target)
{
    return current-target < 0x80000000U;
}

typedef struct { int16_t x, y; } Point;
typedef struct {
    int16_t x, y, w, h;
    uint16_t surface;
} Canvas;

static inline Canvas gfxCanvas(int x, int y, int w, int h)
{
    if (w <= 0 || h <= 0 || w > WIDTH || h > HEIGHT ||
        x < 0 || y < 0 || x > WIDTH-w || y > HEIGHT-h)
        return (Canvas){0};
    return (Canvas){x, y, w, h, SCREEN};
}

/* Independent regions of one persistent offscreen surface. */
static inline Canvas gfxOffscreen(int x, int y, int w, int h)
{
    Canvas c = gfxCanvas(x, y, w, h);
    c.surface = OFFSCREEN;
    return c;
}

static inline bool gfxValidCanvas(Canvas c)
{
    return c.surface <= OFFSCREEN && gfxCanvas(c.x, c.y, c.w, c.h).w > 0;
}

/* Commands carry offsets into the same submission, never CPU pointers.
 * Text anchors are on the baseline. Signed coordinates are canvas-local;
 * clipping, including stroke fringes and glyphs, happens on the MCU. */
typedef struct {
    Canvas canvas;
    uint32_t rgb;
    uint16_t first, count;
    uint8_t op, size, align;
    union {
        char text[TEXT_BYTES];
        Canvas source;
        ImageDraw image;
    };
} Command;

typedef struct {
    uint32_t commands, points, flags;
    Command cmd[MAX_COMMANDS];
    Point point[MAX_POINTS];
} Batch;
