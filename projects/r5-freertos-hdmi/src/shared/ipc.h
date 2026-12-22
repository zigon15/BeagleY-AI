#pragma once

#include "mailbox.h"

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
void cameraWake(void);
void notifyMonitor(void);
void waitForInit(void);
bool waitForSequence(volatile uint32_t *counter, uint32_t sequence);
