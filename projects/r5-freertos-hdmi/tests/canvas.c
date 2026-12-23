#include <assert.h>
#include <stdio.h>
#include "render.h"
#include "plot.h"

static Renderer renderer;
static Graphics graphics;
static Surface surfaces[5];

static bool submit(void *context, const Batch *b)
{
    return renderBatch(context,b);
}

int main(void)
{
    renderInit(&renderer,surfaces[0],surfaces[1],surfaces[2],surfaces[3],surfaces[4]);
    Figure figure = plotFigure(gfxCanvas(0,0,WIDTH,HEIGHT));
    Axes *axes = plotSubplot(&figure,1,1,1);
    float y[] = {0,1,2,3};
    assert(axes && plotLine(axes,NULL,y,4,0xffffff,"Trace"));
    gfxBegin(&graphics,submit,&renderer);
    assert(plotRender(&graphics,&figure) && gfxPresent(&graphics));
    assert(!gfxValidCanvas(gfxCanvas(1,0,WIDTH,HEIGHT)));
    assert(!gfxValidCanvas(gfxCanvas(0,1,WIDTH,HEIGHT)));
    unsigned changed = 0;
    for (size_t i = 0; i < WIDTH*HEIGHT; ++i) {
        assert(!surfaces[0][i] && !surfaces[2][i]);
        changed += surfaces[1][i] != 0;
    }
    assert(changed);
    printf("@INFO Local plot canvas %ux%u passed\r\n",WIDTH,HEIGHT);
}
