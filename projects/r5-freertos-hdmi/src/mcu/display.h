#pragma once
#include "mailbox.h"
#include "render.h"
#include <drivers/hw_include/j722s/cslr_main_ctrl_mmr.h>

enum DisplayState displayStart(const Renderer *renderer);
void displayStop(void);
bool pixelClock(ClockReport *report, const CSL_main_ctrl_mmr_cfg0Regs *ctrl);
bool displayAcquire(Renderer *renderer);
bool displayQueue(Renderer *renderer);
enum DisplayState bridgeStart(void);
