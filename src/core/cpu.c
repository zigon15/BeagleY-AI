#include "cpu.h"
#include <math.h>
#include <string.h>

void cpuStart(CpuHistory *h, const CpuFeed *feed)
{
    memset(h,0,sizeof(*h));
    h->sequence = feed->sequence;
    h->seconds[0] = h->seconds[1] = NAN;
    h->limit = 100;
}

bool cpuUpdate(CpuHistory *h, const CpuFeed *feed)
{
    CpuSample s;
    if (!cpuRead(feed,&h->sequence,&s)) return false;

    /* Do not assume the monitor ran on time. The microsecond low word
     * may wrap during the window, so subtract before converting to float. */
    unsigned first = h->count == CPU_POINTS ? 1 : 0;
    while (first < h->count && s.timeUs-h->timeUs[first] > CPU_SECONDS*1000000U)
        ++first;
    h->count -= first;
    if (first) {
        memmove(h->timeUs,h->timeUs+first,h->count*sizeof(uint32_t));
        for (unsigned j = 0; j < CPU_TRACES; ++j)
            memmove(h->percent[j],h->percent[j]+first,h->count*sizeof(float));
    }
    unsigned i = h->count++;
    h->timeUs[i] = s.timeUs;
    if (!i) h->seconds[1] = NAN;

    /* Clock reads and context switches can differ by a few ticks. Keep
     * the breakdown nonnegative and within the measured non-idle time. */
    uint32_t busy = s.elapsed > s.idle ? s.elapsed-s.idle : 0;
    uint32_t main = s.main < busy ? s.main : busy;
    uint32_t aux = s.aux < busy-main ? s.aux : busy-main;
    h->percent[CPU_MAIN][i] = 100.0f*main/s.elapsed;
    h->percent[CPU_AUX][i] = 100.0f*aux/s.elapsed;
    h->percent[CPU_SYSTEM][i] = 100.0f*(busy-main-aux)/s.elapsed;
    h->percent[CPU_BUSY][i] = 100.0f*busy/s.elapsed;

    float peak = 0;
    for (unsigned j = 0; j < h->count; ++j) {
        h->seconds[j] = -(float)(s.timeUs-h->timeUs[j])*1e-6f;
        if (h->percent[CPU_BUSY][j] > peak) peak = h->percent[CPU_BUSY][j];
    }
    /* Expand immediately, shrink only when most of the axis is empty. */
    if (h->count == 1 || peak > h->limit || peak < 0.4f*h->limit) {
        static const unsigned limits[] = {1,2,5,10,20,40,60,80,100};
        unsigned k = 0;
        while (limits[k] < 100 && limits[k] < peak*1.05f) ++k;
        h->limit = limits[k];
    }
    return true;
}
