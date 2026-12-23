#pragma once
#include "graphics.h"
#include "mailbox.h"
#include "rgb.h"

bool drawScene(Graphics *g, Mailbox *box, unsigned scene, bool changed, uint32_t ms, SceneClock clock);
const char *detectionName(unsigned id);
const char *predictionName(unsigned scene, unsigned id);
