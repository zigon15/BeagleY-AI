#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "frame.h"

#include "geometry.h"
enum { MAX_COMMANDS = 96, MAX_POINTS = 4096, TEXT_BYTES = 48 };
enum { LINE, POLYLINE, TEXT, CLEAR, CACHE, BLIT, IMAGE, CAMERA_VIEW };
/* OPAQUE promises A=255 for every source pixel. INDEX_MAP opts into
 * nearest-neighbour tile caching for small, opaque colour maps. */
enum { FLIP_X = 1, FLIP_Y = 2, FIT = 4, OPAQUE_IMAGE = 8, INDEX_MAP = 16 };
#define IMAGE_FLAGS (FLIP_X|FLIP_Y|FIT|OPAQUE_IMAGE|INDEX_MAP)
typedef struct { int16_t x, y; uint16_t w, h; } ImageRect;
typedef struct {
    FrameHandle frame;
    ImageRect crop, dest;
    uint8_t flags, opacity;
} ImageDraw;
enum { LEFT, CENTER, RIGHT, VERTICAL };
enum { FONT14, FONT18, FONT22, FONT26, FONT32, FONT40, FONT52, FONT_COUNT };
enum { SCREEN, OFFSCREEN };
enum { BEGIN_FRAME = 1, END_FRAME = 2, RESET_TARGETS = 4, BATCH_SLOTS = 2 };
#include "presentation.h"

typedef struct { int16_t x, y; } Point;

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

static inline bool gfxBorrowsImage(const Command *cmd)
{
    return cmd->op == IMAGE || (cmd->op == CAMERA_VIEW && cmd->image.frame.generation);
}

typedef struct {
    uint32_t commands, points, flags;
    Command cmd[MAX_COMMANDS];
    Point point[MAX_POINTS];
} Batch;
