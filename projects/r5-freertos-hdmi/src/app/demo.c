#include "demo.h"
#include <math.h>

/* Synthetic data only. The figure and datasets live in WKUP DDR, never on
 * the task stack or in the command ring. */
enum { N = 401, SAMPLES = 8192, BINS = 241 };
static Figure figure;
static Axes *transient;
static float timeSec[N], sine[N], cosine[N], volts[N], amps[N];
static float timeMs[SAMPLES], capture[2*SAMPLES];
static float frequency[BINS], first[BINS], second[BINS];
static const float tau = 6.283185307f;

bool demoInit(Canvas canvas)
{
    figure = plotFigure(canvas);
    Axes *wave = plotSubplot(&figure,2,2,1);
    Axes *supply = plotSubplot(&figure,2,2,2);
    Axes *current = plotTwinY(&figure,supply);
    transient = plotSubplot(&figure,2,2,3);
    Axes *filter = plotSubplot(&figure,2,2,4);
    if (!wave || !current || !transient || !filter)
        return false;

    plotTitle(wave,"Quadrature signals");
    plotXLabel(wave,"Time (s)");
    plotYLabel(wave,"Amplitude");
    plotTitle(supply,"Voltage and current");
    plotXLabel(supply,"Time (s)");
    plotYLabel(supply,"Voltage (V)");
    plotYLabel(current,"Current (A)");
    plotTitle(transient,"Transient capture");
    plotXLabel(transient,"Time (ms)");
    plotYLabel(transient,"Amplitude (mV)");
    plotHysteresis(transient,true);
    plotTitle(filter,"Low-pass response");
    plotXLabel(filter,"Frequency (Hz)");
    plotYLabel(filter,"Gain (dB)");

    for (int i = 0; i < N; ++i)
        timeSec[i] = 4.0f*i/(N-1);
    for (int i = 0; i < SAMPLES; ++i) {
        timeMs[i] = 8.0f*i/(SAMPLES-1);
        float t = (i%2048)/2048.0f;
        float v = 80*expf(-6*t)*sinf(tau*9*t) + 1.5f*sinf(tau*47*t);
        if (i%2048 == 0) v = 96;
        capture[i] = capture[i+SAMPLES] = v;
    }
    for (int i = 0; i < BINS; ++i)
        frequency[i] = powf(10, 1+4.0f*i/(BINS-1));

    return plotXLim(wave,0,4) && plotYLim(wave,-1.2f,1.2f) &&
           plotLine(wave,timeSec,sine,N,0x00d4ff,"Sine") &&
           plotLine(wave,timeSec,cosine,N,0xff9f43,"Cosine") &&
           plotXLim(supply,0,4) && plotYLim(supply,10,14) && plotYLim(current,0,2) &&
           plotLine(supply,timeSec,volts,N,0x5ce0bd,"Voltage") &&
           plotLine(current,timeSec,amps,N,0xc19bff,"Current") &&
           plotLine(transient,timeMs,capture,SAMPLES,0xffbd63,"8,192 samples") &&
           plotXLog(filter,true) && plotXLim(filter,10,100000) && plotYLim(filter,-100,5) &&
           plotLine(filter,frequency,first,BINS,0x00d4ff,"First order") &&
           plotLine(filter,frequency,second,BINS,0xff7391,"Second order");
}

bool demoGenerate(uint32_t elapsedMs)
{
    float phase = tau*(elapsedMs%8000)/8000;
    for (int i = 0; i < N; ++i) {
        float t = tau*timeSec[i];
        sine[i] = sinf(t+4*phase);
        cosine[i] = cosf(t+4*phase);
        float load = sinf(t*0.5f+2*phase);
        amps[i] = 1 + 0.8f*load/sqrtf(0.1f+load*load);
        volts[i] = 13.4f - 1.3f*amps[i] + 0.14f*sinf(3*t+12*phase);
    }
    const float *window = capture + (elapsedMs%8000)*SAMPLES/8000;
    float cutoff = 1000*powf(10, 0.4f*sinf(phase));
    for (int i = 0; i < BINS; ++i) {
        float r = frequency[i]/cutoff;
        first[i] = -10*log10f(1+r*r);
        second[i] = -10*log10f(1+r*r*r*r);
    }
    return plotSetData(transient,0,timeMs,window,SAMPLES);
}

bool demoDraw(Graphics *g)
{
    return plotRender(g,&figure);
}
