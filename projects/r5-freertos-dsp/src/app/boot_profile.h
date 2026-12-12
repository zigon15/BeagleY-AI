#pragma once

#include <stdbool.h>
#include <stdint.h>

/* GTC counts unless explicitly marked otherwise. */
struct wkup_timing {
    uint64_t main, systemReady, uartReady, serverReady, servicesReady, entry;
    uint64_t uartTask, monitorTask, request, result;
    uint32_t blockedUs, calibrationUs;
    bool notify;
};

extern struct wkup_timing wkup;
void reportBootTiming(uint32_t hz, uint64_t appUs, uint64_t roundTripUs);
