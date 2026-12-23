#include "segment.h"
#include "pattern.h"
#include <assert.h>
#include <stdio.h>

static uint8_t image[WIDTH*HEIGHT*3/2], tensor[3*AI_INPUT*AI_INPUT];

/* Evaluate the proposed MSC -> model-sized NV12 -> planar RGB path.
 * Even a perfect luma resize cannot preserve independent chroma for these
 * adjacent samples. A 4:2:0 intermediate stores only one UV pair per 2x2. */
static void checkChroma(void)
{
    static uint8_t scaled[AI_INPUT*AI_INPUT*3/2], packed[sizeof(tensor)];
    memset(image,128,sizeof(image));
    memset(scaled,128,sizeof(scaled));
    unsigned x0 = WIDTH/(2*AI_INPUT), x1 = 3*WIDTH/(2*AI_INPUT);
    assert(x0/2 != x1/2);
    image[WIDTH*HEIGHT+(x0&~1u)] = 96;
    image[WIDTH*HEIGHT+(x1&~1u)] = 160;
    assert(prepareInput(tensor,image,(FrameInfo){WIDTH,HEIGHT,WIDTH,NV12,0,0}));
    const unsigned blue = 2*AI_INPUT*AI_INPUT;
    assert(tensor[blue] != tensor[blue+1]);
    for (unsigned u = 0; u < 256; u+=17) {
        scaled[AI_INPUT*AI_INPUT] = u;
        assert(prepareInput(packed,scaled,(FrameInfo){AI_INPUT,AI_INPUT,AI_INPUT,NV12,0,0}));
        assert(packed[blue] == packed[blue+1] && memcmp(tensor,packed,sizeof(tensor)));
    }
    puts("@INFO Model-sized NV12 loses source chroma on the alternating-UV test; keeping direct RGB sampling\r");
}

int main(int argc, char **argv)
{
    assert(argc == 2);
    FrameInfo nv12 = {WIDTH,HEIGHT,WIDTH,NV12,0,0};
    nv12Pattern(image,false);
    assert(prepareInput(tensor,image,nv12));
    for (unsigned i = 0; i < AI_INPUT*AI_INPUT; ++i) {
        unsigned rgb = rgbBar(i%AI_INPUT/(AI_INPUT/BAR_COUNT));
        for (unsigned ch = 0; ch < 3; ++ch) {
            int expected = (rgb>>(16-8*ch))&255;
            int actual = tensor[i+AI_INPUT*AI_INPUT*ch];
            assert(actual >= expected-1 && actual <= expected+1);
        }
    }
    FILE *file = fopen(argv[1],"wb");
    assert(file && fwrite(tensor,1,sizeof(tensor),file) == sizeof(tensor) && !fclose(file));
    static uint8_t bars[sizeof(tensor)];
    prepareBars(bars);
    assert(!memcmp(tensor,bars,sizeof(bars)));
    assert(prepareYolo(tensor,image,nv12));
    for (unsigned c = 0; c < 3; ++c)
        for (unsigned y = 0; y < YOLO_INPUT; ++y)
            for (unsigned x = 0; x < YOLO_INPUT; ++x) {
                int expected = y >= YOLO_HEIGHT ? 114 : (rgbBar(x*BAR_COUNT/YOLO_INPUT)>>(8*c))&255;
                int actual = tensor[(c*YOLO_INPUT+y)*YOLO_INPUT+x];
                assert(actual >= expected-1 && actual <= expected+1);
            }
    const uint8_t padded[] = {16,16,0,0,235,235,0,0,128,128,0,0};
    assert(prepareInput(tensor,padded,(FrameInfo){2,2,4,NV12,0,0}));
    assert(tensor[AI_INPUT*AI_INPUT/2-1] == 0 && tensor[AI_INPUT*AI_INPUT/2] == 255);
    assert(!prepareInput(tensor,image,(FrameInfo){2,2,2,GRAY8,0,0}));
    checkChroma();
    puts("@INFO NV12 pitch, full-frame RGB and corner-padded YOLO BGR passed\r");
}
