#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include "scaler.h"
#include "pattern.h"

static CSL_dss_vidRegs vid;
static uint8_t image[WIDTH*HEIGHT*3/2];

static int field(uint32_t value, unsigned shift, unsigned bits)
{
    unsigned sign = 1U<<(bits-1);
    return (int)(((value>>shift) & (2*sign-1)) ^ sign) - (int)sign;
}

/* Reconstruct the five taps from the hardware's mirrored phase layout.
 * At phase 8 both central samples have C0 weight. Treating it like a
 * three-tap filter doubles the old half-pixel response to neutral UV. */
static int sum(const volatile uint32_t *center, const volatile uint32_t *side, unsigned phase)
{
    unsigned i = phase <= 8 ? phase : 16-phase, j = (16-i)%16;
    int c0 = center[i] & 1023;
    int c1 = field(side[i],10,10), c2 = field(side[i],20,10);
    if (i == 8) return 2*(c0+c1)+c2;
    return c0+c1+c2+field(side[j],10,10)+field(side[j],20,10);
}

static void scale(unsigned w, unsigned h, unsigned centerH, unsigned centerV)
{
    videoSize(&vid,w,h);
    VideoReport s = {0};
    videoReadback(&vid,&s);
    assert((s.attributes & CSL_DSS_VID_ATTRIBUTES_VERTICALTAPS_MASK) != 0);
    assert((s.attributes & CSL_DSS_VID_ATTRIBUTES_RESIZEENABLE_MASK) ==
           CSL_DSS_VID_ATTRIBUTES_RESIZEENABLE_MASK);
    assert(s.attributes & CSL_DSS_VID_ATTRIBUTES_COLORCONVENABLE_MASK);
    assert(s.attributes & CSL_DSS_VID_ATTRIBUTES_FULLRANGE_MASK);
    assert(((s.attributes & CSL_DSS_VID_ATTRIBUTES_FORMAT_MASK)>>CSL_DSS_VID_ATTRIBUTES_FORMAT_SHIFT)
           == CSL_DSS_VID_ATTRIBUTES_FORMAT_VAL_YUV420_NV12);
    assert(s.size == ((h-1)<<16 | (w-1)));
    assert(s.fir[0] == 2097152ULL*WIDTH/w && s.fir[1] == 2097152ULL*HEIGHT/h);
    assert(s.fir[2] == s.fir[0]/2 && s.fir[3] == s.fir[1]/2);
    assert(vid.FIR_COEF_H0[0] == centerH && vid.FIR_COEF_V0[0] == centerV);
    for (unsigned i = 0; i < 2; ++i)
        assert(s.center[i] == 309 && s.side[i] == 0x002f2800);
    for (unsigned i = 0; i < 16; ++i) {
        assert(sum(vid.FIR_COEF_H0,vid.FIR_COEF_H12,i) == 512);
        assert(sum(vid.FIR_COEF_V0,vid.FIR_COEF_V12,i) == 512);
        assert(sum(vid.FIR_COEF_H0_C,vid.FIR_COEF_H12_C,i) == 512);
        assert(sum(vid.FIR_COEF_V0_C,vid.FIR_COEF_V12_C,i) == 512);
    }
}

static void checkPixel(const VideoReport *s, unsigned x, unsigned y, uint32_t rgb, int tolerance)
{
    const uint8_t *uv = image+WIDTH*HEIGHT+(y/2)*WIDTH+(x&~1U);
    const int codes[] = {image[y*WIDTH+x],uv[1],uv[0]};
    for (unsigned row = 0; row < 3; ++row) {
        int total = 0;
        for (unsigned k = 0; k < 3; ++k) {
            unsigned i = row*3+k;
            int weight = field(s->csc[i/2],16*(i%2),11);
            int offset = field(s->csc[5+k/2],3+16*(k%2),13);
            total += weight*(16*codes[k]+offset);
        }
        int out = (total+2048)>>12;
        out = out < 0 ? 0 : out > 255 ? 255 : out;
        int expected = (rgb>>(16-row*8)) & 255;
        assert(abs(out-expected) <= tolerance);
    }
}

int main(void)
{
    videoColorInit(&vid);
    scaleOpaqueRgb(&vid);
    assert(vid.PICTURE_SIZE == ((HEIGHT/2-1)<<16 | (WIDTH/2-1)));
    assert(vid.FIRH == 1U<<20 && vid.FIRV == 1U<<20);
    assert(!(vid.ATTRIBUTES & CSL_DSS_VID_ATTRIBUTES_COLORCONVENABLE_MASK));
    scale(WIDTH,HEIGHT,512,512);
    assert(vid.PICTURE_SIZE == ((HEIGHT-1)<<16 | (WIDTH-1)));
    scale(1280,720,404,404);
    scale(960,540,290,290);
    scale(1279,HEIGHT,290,512);
    scale(WIDTH,720,512,404);
    scale(WIDTH,HEIGHT,512,512);
    VideoReport s = {0};
    videoReadback(&vid,&s);
    assert(!(s.csc[6]>>16) && !s.csc[7]);
    nv12Pattern(image,false);
    for (unsigned i = 0; i < BAR_COUNT; ++i) {
        checkPixel(&s,i*BAR_WIDTH,0,rgbBar(i),1);
        checkPixel(&s,(i+1)*BAR_WIDTH-1,HEIGHT-1,rgbBar(i),1);
    }
    nv12Pattern(image,true);
    for (unsigned i = WIDTH*HEIGHT; i < sizeof(image); ++i) assert(image[i] == 128);
    assert(image[0] == 16 && image[WIDTH-1] == 235);
    for (unsigned x = 0; x < WIDTH; ++x) {
        if (x) assert(image[x] >= image[x-1] && image[x] <= image[x-1]+1);
        unsigned level = ((image[x]-16)*255+109)/219;
        checkPixel(&s,x,HEIGHT/2,level*0x010101U,1);
    }
    puts("@INFO DSS five-tap phase sums, BT.601 color bars, gray ramp and register readback passed\r");
}
