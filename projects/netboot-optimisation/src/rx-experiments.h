#pragma once
#include <stdbool.h>

typedef enum { SUM_CPU, SUM_CHECK, SUM_CPSW } ChecksumMode;
extern ChecksumMode checksumMode;
extern unsigned prefetchLines;
extern unsigned cpswGood, softwareChecks, disagreements;

static inline bool labCheckUdp(bool good)
{
    if (good && checksumMode != SUM_CPU) ++cpswGood;
    if (good && checksumMode == SUM_CPSW) return false;
    ++softwareChecks;
    return true;
}
