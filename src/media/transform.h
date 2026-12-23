#pragma once
#include <stdint.h>

/* Map a source rectangle to the active (unpadded) area of a tensor. All
 * coordinates are relative to pixel edges; sample at destination centers. */
typedef struct {
    unsigned left, top, width, height;
    unsigned activeWidth, activeHeight;
} ImageTransform;

static inline unsigned imageSample(unsigned index, unsigned src, unsigned dst)
{
    return ((2*index+1)*src)/(2*dst);
}

/* First pixel whose center selects this source cell. Exact inverse of
 * imageSample, including ties at half-pixel boundaries. */
static inline unsigned imageBoundary(unsigned cell, unsigned src, unsigned dst)
{
    return (cell*dst+(src-1)/2)/src;
}

static inline float imageSourceX(ImageTransform t, float x)
{
    return t.left+x*((float)t.width/t.activeWidth);
}

static inline float imageSourceY(ImageTransform t, float y)
{
    return t.top+y*((float)t.height/t.activeHeight);
}

static inline int imagePanel(int coordinate, unsigned source, unsigned panel)
{
    int64_t numerator = (int64_t)coordinate*panel;
    return (int)(numerator/(int64_t)source);
}
