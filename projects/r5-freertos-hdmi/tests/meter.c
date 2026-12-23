#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "camera.h"
#include "imx219.h"
#include "meter.h"
#include "tone.h"
#include "denoise.h"

static void step(CameraFit *fit, CameraSettings *s, const Meter *m, const CameraReading *r, uint32_t frame)
{
    adjustCamera(fit,s,m,r,frame,(uint64_t)frame*1000000/30);
}

static void exposureTest(void)
{
    CameraSettings s = cameraDefaults(false);
    CameraReading dark = {.luma=24}, bright = {.luma=220};
    Meter m = {0};
    CameraFit fit;
    startFit(&fit,0,0,true);
    for (unsigned i = 1; i <= 64; ++i) {
        unsigned old = s.exposure;
        step(&fit,&s,&m,&dark,i);
        assert(s.exposure >= old && s.exposure <= EXPOSURE_MAX);
        assert(s.gain == GAIN_ONE || s.exposure == EXPOSURE_MAX);
        if (i <= SENSOR_INTERVAL) assert(s.gain == 308); /* one 4x request */
    }
    assert(fit.phase == FIT_LIMIT && fit.elapsedFrames <= 15);
    assert(s.exposure == EXPOSURE_MAX && s.gain == 10*GAIN_ONE);
    assert(exposureLines(s.exposure) <= 1763-4 && gainCode(s.gain) <= 232);
    for (unsigned i = 65; i <= 128; ++i) step(&fit,&s,&m,&bright,i);
    assert(s.exposure == EXPOSURE_MIN && s.gain == GAIN_ONE);
    assert(exposureLines(s.exposure) == 4);
    assert(cameraSetting(&s,SET_EXPOSURE,10000));
    startFit(&fit,0,0,true);
    step(&fit,&s,&m,&dark,1);
    assert(s.exposure == 10000 && s.gain > GAIN_ONE);
    assert(cameraSetting(&s,SET_GAIN,2));
    step(&fit,&s,&m,&bright,4);
    assert(s.exposure == 10000 && s.gain == 2*GAIN_ONE);
    assert(cameraSetting(&s,SET_EXPOSURE,0));
    step(&fit,&s,&m,&dark,7);
    assert(s.exposure > 10000 && s.gain == 2*GAIN_ONE);
    assert(cameraSetting(&s,SET_AUTO,1) && s.automatic == AUTO_ALL);
    s = cameraDefaults(false);
    startFit(&fit,0,0,true);
    step(&fit,&s,&m,&(CameraReading){.luma=115},1);
    assert(s.exposure == 10000);
    assert(fit.phase == FIT_WAIT_WB);
    step(&fit,&s,&m,&(CameraReading){.luma=94,.clipped=90},2);
    assert(s.exposure < 10000);
    assert(!cameraSetting(&s,SET_GAIN,11) && !cameraSetting(&s,SET_EXPOSURE,33251));
}

static unsigned simulate(unsigned profile)
{
    CameraSettings s = cameraDefaults(false);
    assert(cameraSetting(&s,SET_RESPONSE,profile));
    CameraFit fit;
    startFit(&fit,0,0,true);
    CameraSettings pipeline[3] = {s,s,s};
    unsigned startup = 0;
    for (unsigned scene = 0; scene < 2; ++scene) {
        unsigned target = scene ? 6000 : 75000;
        Meter m = {0};
        for (unsigned n = 0; n < GRID_COUNT; ++n)
            addSite(&m,scene ? 200 : 110,200,200,scene ? 105 : 130);
        for (unsigned i = 0; i < 60; ++i) {
            unsigned frame = scene*60+i+1;
            /* A write affects the third following capture. */
            CameraSettings visible = pipeline[i%3];
            double signal = exposureLines(visible.exposure)*(3448.0/182.4)*256/(256-gainCode(visible.gain));
            unsigned y = limit(16+96*sqrt(signal/target),16,235);
            step(&fit,&s,&m,&(CameraReading){.luma=y},frame);
            pipeline[i%3] = s;
            if (i == 1) assert(fit.phase == FIT_ACQUIRE);
            if (i >= 40) assert(y >= 106 && y <= 118 && fit.phase == FIT_TRACK);
        }
        assert(fit.elapsedFrames <= (profile == RESPONSE_FAST ? 15U : 30U));
        assert(fit.elapsedMs <= (profile == RESPONSE_FAST ? 500U : 1000U));
        if (!scene) startup = fit.elapsedFrames;
        assert(scene ? s.gain == GAIN_ONE : s.gain > GAIN_ONE);
    }
    return startup;
}

static void trackingTest(void)
{
    CameraSettings s = cameraDefaults(false);
    CameraFit fit;
    const Meter neutral = {.red=10000,.green=10000,.blue=10000,.neutral=100};
    const CameraReading target = {.luma=112}, flash = {.luma=235,.clipped=1000};
    startFit(&fit,0,UINT32_MAX-6,true);
    for (unsigned i = 0; i < 3; ++i)
        adjustCamera(&fit,&s,&neutral,&target,UINT32_MAX-5+i,(i+1)*33333);
    assert(fit.phase == FIT_TRACK && fit.elapsedFrames == 3 && fit.elapsedMs == 99);
    adjustCamera(&fit,&s,&neutral,&flash,UINT32_MAX-2,133333);
    adjustCamera(&fit,&s,&neutral,&target,UINT32_MAX-1,166666);
    assert(s.exposure == 10000 && fit.phase == FIT_TRACK);
    adjustCamera(&fit,&s,&neutral,&flash,UINT32_MAX,200000);
    adjustCamera(&fit,&s,&neutral,&flash,0,233333);
    /* Y=235 gives Q8 ratio (112 + 49) / 2 = 80, above the 64 floor. */
    assert(fit.phase == FIT_ACQUIRE && s.exposure == 3125);
    adjustCamera(&fit,&s,&neutral,&flash,1,266666);
    adjustCamera(&fit,&s,&neutral,&flash,2,300000);
    assert(s.exposure == 3125);
    for (unsigned i = 3; i < 6; ++i)
        adjustCamera(&fit,&s,&neutral,&target,i,233333+i*33333);
    assert(fit.phase == FIT_TRACK && fit.elapsedFrames == 6);
}

static void whiteTest(void)
{
    CameraSettings s = cameraDefaults(false);
    CameraReading ok = {.luma=112};
    CameraFit fit;
    startFit(&fit,0,0,true);
    Meter m = {0};
    for (unsigned i = 0; i < GRID_COUNT; ++i) {
        addSite(&m,1,1,1,1);
        addSite(&m,940,800,830,400);
        addSite(&m,255,39,39,30);
    }
    assert(!m.neutral && m.clipped == GRID_COUNT);
    step(&fit,&s,&m,&ok,1);
    assert(s.red == WB_ONE && s.blue == WB_ONE);
    for (unsigned i = 0; i < GRID_COUNT; ++i) addSite(&m,100,199,201,150);
    step(&fit,&s,&m,&ok,2);
    assert(s.red == WB_ONE+256);
    for (unsigned i = 3; i < 50; ++i) step(&fit,&s,&m,&ok,i);
    assert(s.red > 1016 && s.red <= 1024 && s.blue > 674 && s.blue <= 682);
    assert(cameraSetting(&s,SET_AUTO,0));
    CameraSettings frozen = s;
    startFit(&fit,0,0,false);
    step(&fit,&s,&(Meter){.neutral=128,.red=300,.green=300,.blue=300},&(CameraReading){.luma=16},50);
    assert(fit.phase == FIT_MANUAL);
    assert(s.red == frozen.red && s.blue == frozen.blue && s.exposure == frozen.exposure);
    assert(cameraSetting(&s,SET_WB,packWhite(150,100,250)));
    assert(s.red == 768 && s.green == 512 && s.blue == 1280);
    assert(cameraSetting(&s,SET_WB,0) && s.automatic == AUTO_WB);
    assert(!cameraSetting(&s,SET_WB,packWhite(100,0,200)));
    CameraSettings bars = cameraDefaults(true);
    assert(!bars.automatic && !bars.ccm && bars.red == WB_ONE && bars.blue == WB_ONE);
    assert(!bars.dpc && bars.noise == NOISE_OFF);
}

static void filters(void)
{
    CameraSettings s = cameraDefaults(false);
    assert(s.dpc == DPC_AUTO && selectDpc(&s,DPC_OFF) == DPC_HIGH && s.noise == NOISE_OFF && s.fast);
    for (unsigned mode = DPC_OFF; mode <= DPC_LOW; ++mode) {
        assert(cameraSetting(&s,SET_DPC,mode) && s.noise == NOISE_OFF);
        s.gain = GAIN_MAX*GAIN_ONE;
        assert(selectDpc(&s,DPC_MEDIUM) == mode);
    }
    assert(cameraSetting(&s,SET_DPC,DPC_AUTO));
    assert(!cameraSetting(&s,SET_DPC,DPC_AUTO+1) && s.dpc == DPC_AUTO);
    assert(!cameraSetting(&s,SET_DPC,256) && s.dpc == DPC_AUTO);
    assert(cameraSetting(&s,SET_NOISE,NOISE_AUTO) && s.dpc == DPC_AUTO);
    assert(selectDpc(&s,DPC_OFF) == DPC_LOW);
    for (unsigned gain = 2; gain <= 8; gain *= 4) {
        unsigned before = gain == 2 ? DPC_HIGH : DPC_MEDIUM;
        unsigned after = gain == 2 ? DPC_MEDIUM : DPC_LOW;
        s.gain = gain*GAIN_ONE;
        assert(selectDpc(&s,before) == after);
        --s.gain;
        assert(selectDpc(&s,before) == before && selectDpc(&s,after) == after);
        s.gain = gain*GAIN_ONE-GAIN_ONE/8;
        assert(selectDpc(&s,after) == after);
        --s.gain;
        assert(selectDpc(&s,after) == before);
    }
    assert(cameraSetting(&s,SET_DPC,DPC_OFF) && !s.dpc && s.noise == NOISE_AUTO);
    assert(cameraSetting(&s,SET_NOISE,NOISE_HIGH) && selectNoise(&s,0) == NOISE_HIGH);
    assert(!cameraSetting(&s,SET_NOISE,NOISE_AUTO+1));
    assert(cameraSetting(&s,SET_NOISE,NOISE_AUTO));
    for (unsigned i = 0; i < 4; ++i) {
        s.gain = GAIN_ONE<<i;
        assert(selectNoise(&s,0) == i+1);
        if (i) {
            --s.gain;
            assert(selectNoise(&s,i+1) == i+1);
            s.gain -= GAIN_ONE/8;
            assert(selectNoise(&s,i+1) == i);
        }
    }
    assert(thresholdScale(0,NOISE_LOW) == 32 && thresholdScale(2,NOISE_HIGH) == 16);
    assert(NSF_MODE == 16 && NSF_KNEE == 32);
    assert(dpcThreshold[0] == 25 && dpcThreshold[7] == 204 && dpcSlope[4] == 1);
    for (unsigned i = 0; i < 4; ++i) {
        assert(noiseCurve[i][4][0] == 7000 && noiseCurve[i][4][1] == 140 && noiseCurve[i][4][2] == 34);
        for (unsigned j = 1; j < 12; ++j) assert(noiseCurve[i][j][0] > noiseCurve[i][j-1][0]);
    }
}

static void meteringTest(void)
{
    static uint16_t stats[H3A_BYTES/2];
    FrameStore store = {0};
    FrameHandle raw = frameBegin(&store,RAW_CAPTURE,rawFormat);
    FrameHandle video = frameBegin(&store,VIDEO,videoFormat);
    const unsigned site[] = {100,200,220,160};
    uint8_t *p = framePixels(raw);
    for (unsigned y = 0; y < HEIGHT; ++y)
        for (unsigned x = 0; x < WIDTH; ++x) {
            unsigned value = 64+site[2*(y&1)+(x&1)];
            *p++ = value;
            *p++ = value>>8;
        }
    memset(framePixels(video),89,WIDTH*HEIGHT);
    assert(framePublish(&store,raw,31,0) && framePublish(&store,video,31,0));
    Meter m;
    CameraReading reading;
    assert(!meterFrame(&m,&reading,&store,32,NULL));
    assert(meterFrame(&m,&reading,&store,31,NULL) && !reading.h3a);
    assert(reading.luma == 89 && reading.neutral == GRID_COUNT && !reading.clipped);
    assert(m.red == GRID_COUNT*100 && m.green == GRID_COUNT*210 && m.blue == GRID_COUNT*160);
    Meter expected = m;
    /* Poison the count packets, reserved words and black row. */
    memset(stats,0xff,sizeof(stats));
    for (unsigned row = 0; row < 16; ++row)
        for (unsigned col = 0; col < 32; ++col) {
            unsigned word = row*288+(col/8)*72+(col%8)*8;
            for (unsigned j = 0; j < 4; ++j) stats[word+j] = 60*site[j];
        }
    assert(meterFrame(&m,&reading,&store,31,stats) && reading.h3a);
    assert(m.red == expected.red && m.green == expected.green && m.blue == expected.blue);
    stats[0] = UINT16_MAX;
    assert(meterFrame(&m,&reading,&store,31,stats) && !reading.h3a && m.red == expected.red);
    memset(stats,0,sizeof(stats));
    assert(meterFrame(&m,&reading,&store,31,stats) && !reading.h3a);
    assert(!store.bank[RAW_CAPTURE].slots[raw.slot].refs[PROCESSOR]);
    assert(!store.bank[VIDEO].slots[video.slot].refs[PROCESSOR]);
}

static void toneTest(void)
{
    uint32_t base[513], result[513];
    CameraSettings s = cameraDefaults(false);
    int32_t matrix[3][4];
    cameraMatrix(matrix,s.ccm);
    assert(matrix[0][2] == 59);
    cameraMatrix(matrix,cameraDefaults(true).ccm);
    for (unsigned row = 0; row < 3; ++row)
        for (unsigned col = 0; col < 4; ++col)
            assert(matrix[row][col] == (row == col ? 256 : 0));
    cameraMatrix(matrix,s.ccm);
    assert(matrix[0][2] == 59 && matrix[1][0] == -76);
    assert(cameraSetting(&s,SET_CCM,0) && !s.ccm);
    for (unsigned i = 0; i <= 512; ++i) base[i] = i < 512 ? 2*i : 1023;
    cameraTone(result,base,&s);
    assert(!memcmp(result,base,sizeof(base)));
    assert(cameraSetting(&s,SET_GAMMA,150));
    cameraTone(result,base,&s);
    assert(result[100] > base[100] && !result[0] && result[512] == 1023);
    assert(cameraSetting(&s,SET_GAMMA,100) && cameraSetting(&s,SET_CONTRAST,130));
    cameraTone(result,base,&s);
    assert(result[100] < base[100] && result[400] > base[400]);
    for (unsigned i = 1; i <= 512; ++i) assert(result[i] >= result[i-1] && result[i] <= 1023);
    for (unsigned i = 0; i <= SATURATION_MAX; ++i) {
        int32_t w[3][3] = {{66,129,25}};
        cameraChroma(w,i);
        assert(w[0][0] == 66 && w[0][1] == 129 && w[0][2] == 25);
        for (unsigned j = 1; j < 3; ++j) assert(w[j][0]+w[j][1]+w[j][2] == 0);
        if (i == 100) assert(w[1][0] == -38 && w[1][1] == -74 && w[2][1] == -94);
        if (!i) assert(w[1][0] == 0 && w[1][2] == 0 && w[2][0] == 0 && w[2][2] == 0);
    }
}

int main(void)
{
    exposureTest();
    unsigned fast = simulate(RESPONSE_FAST), normal = simulate(RESPONSE_NORMAL);
    assert(fast < normal);
    trackingTest();
    printf("@INFO Simulated 30 fps startup with sensor delay: fast %u frames, normal %u frames\r\n",
           fast,normal);
    filters();
    whiteTest();
    meteringTest();
    toneTest();
    puts("@INFO Exposure convergence, manual overrides, white balance, H3A layout and tone controls passed\r");
}
