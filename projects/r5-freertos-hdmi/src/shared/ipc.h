#pragma once

#include "mailbox.h"

static inline bool monitorFeedEnabled(void)
{
    unsigned scene = MAILBOX->scene;
#ifdef BUILD_C75X
    return inferenceScene(scene);
#else
    return scene == DASHBOARD || inferenceScene(scene);
#endif
}

bool startMonitor(void);
void monitorWake(void);
void yieldToMonitor(void);
void reportMonitors(void);
void reportDisplay(void);
void reportClocks(void);
bool requestRetry(void);
bool startCli(void);
bool listenForFrames(void);
void notifyPeer(void);
void notifyCamera(void);
void notifyAi(void);
void cameraWake(void);
void notifyMonitor(void);
void waitForInit(void);
bool waitForSequence(volatile uint32_t *counter, uint32_t sequence);
