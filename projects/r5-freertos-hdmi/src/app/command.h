#pragma once

#include <stdbool.h>
#include <stdint.h>

enum { LINE_BYTES = 32, HISTORY = 8 };
typedef struct {
    char bytes[LINE_BYTES], draft[LINE_BYTES], history[HISTORY][LINE_BYTES];
    unsigned used, cursor, draftCursor, next, count, depth;
    unsigned escape, parameter;
    unsigned value;
    unsigned lens[4];
    bool overflow, cr;
} CommandLine;

enum Input {
    IGNORE, ECHO, ERASE, REDRAW, EMPTY, TOO_LONG, UNKNOWN, HELP, STATUS, CLOCKS,
    MONITOR, RETRY, RESET_BOOT, PROFILE, MODE_MAILBOX, MODE_FIFO, STATS_CMD, BENCH_CMD,
    CAM_PROBE, CAM_START, CAM_STOP, CAM_TEST, CAM_PATTERN, CAM_EXPOSURE, CAM_GAIN,
    CAM_RAW, CAM_GRAY, CAM_RGB, CAM_AUTO, CAM_WB, CAM_SATURATION, CAM_CONTRAST,
    CAM_GAMMA, CAM_CCM, CAM_METER, CAM_RESPONSE, CAM_DPC, CAM_NOISE,
    CAM_DSS, CAM_STATUS, CAM_MODES, CAM_BENCH,
    DEMO_PLOTS, DEMO_IMAGES, DEMO_CAMERA, DEMO_PREVIEW, DEMO_YOLO,
    AI_START, AI_STOP, AI_STATUS, AI_BENCH, AI_PROFILE, AI_STATS, AI_THRESHOLD, AI_MODELS,
    DEMO_VISION, AI_FULLSCREEN, AI_OVERLAY, AI_FREEZE, AI_PIXELATE, AI_LINE, AI_PALETTE,
    AI_CONTOURS, AI_LENS, AI_GRID, AI_ALIGNMENT, DMA_REPORT, DMA_MODE, DMA_BENCH, MEMORY_REPORT, DISPLAY_PLANES, DISPLAY_DIRECT
};

enum Input commandInput(CommandLine *line, uint8_t ch);
const char *dpcName(unsigned mode);
