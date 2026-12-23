#pragma once
#include "display.h"
#include <drivers/hw_include/j722s/cslr_main_ctrl_mmr.h>
bool pixelClock(ClockReport *report, const CSL_main_ctrl_mmr_cfg0Regs *ctrl);
enum DisplayState bridgeStart(DisplayChannel *channel);
