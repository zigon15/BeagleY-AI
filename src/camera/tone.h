#pragma once

#include <math.h>
#include <string.h>
#include "camera_controls.h"

static inline void cameraMatrix(int32_t weights[3][4], bool calibrated)
{
    static const int32_t sensor[3][4] = {{442,-245,59,0},{-76,364,-32,0},{0,-185,441,0}};
    static const int32_t identity[3][4] = {{256,0,0,0},{0,256,0,0},{0,0,256,0}};
    memcpy(weights,calibrated ? sensor : identity,sizeof(sensor));
}

/* Rebuild from the factory curve, never from the last adjusted table.
 * This runs only when the user changes tone settings. */
static inline void cameraTone(uint32_t *dst, const uint32_t *base, const CameraSettings *s)
{
    for (unsigned i = 0; i < 513; ++i) {
        float v = base[i];
        if (s->gamma != 100) v = 1023.0f*powf(v/1023.0f,100.0f/s->gamma);
        v = (v-511.5f)*(s->contrast/100.0f)+511.5f;
        dst[i] = v <= 0 ? 0 : v >= 1023 ? 1023 : (uint32_t)(v+0.5f);
    }
}

static inline void cameraChroma(int32_t weights[3][3], unsigned saturation)
{
    /* Scale Cb and Cr around neutral. Each row must sum to zero even
     * after rounding, otherwise a gray input acquires a color cast. */
    int a = (38*saturation+50)/100, b = (112*saturation+50)/100;
    int c = (18*saturation+50)/100;
    weights[1][0] = -a; weights[1][1] = a-b; weights[1][2] = b;
    weights[2][0] = b; weights[2][1] = c-b; weights[2][2] = -c;
}
