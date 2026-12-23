#pragma once
#include <stdint.h>
#ifndef MEDIA_WIDTH
#define MEDIA_WIDTH 1920
#endif
#ifndef MEDIA_HEIGHT
#define MEDIA_HEIGHT 1080
#endif
enum { WIDTH = MEDIA_WIDTH, HEIGHT = MEDIA_HEIGHT };
_Static_assert(WIDTH > 0 && WIDTH <= 32767 && HEIGHT > 0 && HEIGHT <= 32767,
               "signed canvas coordinates");
typedef struct {
    int16_t x, y, w, h;
    uint16_t surface;
} Canvas;
