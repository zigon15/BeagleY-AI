#pragma once
#include "frame.h"
#include "geometry.h"
#include "presentation.h"

enum DisplayState {
    BOOTING, STARTING, SCANOUT, RUNNING, CLOCK_ERROR, DSS_ERROR,
    I2C_ERROR, BRIDGE_ERROR, VIDEO_ERROR, COMMAND_ERROR, FLIP_ERROR, MCU_ERROR
};
enum { PIXEL_HZ = 148500000, MAX_CLOCK_STEPS = 28, NO_CLOCK = 0xffff };
typedef struct {
    char operation[28];
    uint16_t device, clock;
    uint32_t value;
    int32_t status;
    bool valid;
} ClockStep;
typedef struct {
    ClockStep step[MAX_CLOCK_STEPS];
    uint32_t count, pixelHz, sysStatus;
    bool pixelRead, resetRead;
} ClockReport;
typedef struct {
    volatile uint32_t request, done;
    uint32_t attributes, base, uv, size, fir[4], center[2], side[2], csc[8];
    uint32_t vsync, generation;
} VideoReport;
enum { DISPLAY_PROBES = 4 };
typedef struct {
    volatile uint32_t value, changes, transients;
} DisplaySignature;
typedef struct {
    volatile uint32_t mode, rendered, presented, discarded, repeated, retired;
    volatile uint32_t bridgeId, bridgeStatus, underflows, vsyncs, planes;
    volatile uint32_t sourceId;
    volatile uint32_t syncLost, starvation[2], fifo[2], lastFault, faultSequence;
    DisplaySignature signatures[DISPLAY_PROBES];
    ClockReport clocks;
    VideoReport video;
} DisplayChannel;
typedef struct {
    unsigned slot;
    uint32_t *pixels;
    Canvas video;
    bool videoOnly;
} DisplayFrame;
typedef struct {
    DisplayChannel *channel;
    FrameStore *frames;
    uint32_t *buffers[SCANOUT_BUFFERS];
    /* IRQ-safe hooks. Slots stay owned until a swap or replacement. */
    void (*retired)(unsigned slot, uint32_t now, bool shown);
    void (*captured)(uint32_t timestamp, uint32_t now);
    void (*credit)(void);
    /* Optional, non-overlapping output regions for DSS signature capture. */
    Canvas probes[DISPLAY_PROBES];
} DisplayConfig;

enum DisplayState displayStart(const DisplayConfig *config);
void displayStop(void);
bool displayAcquire(DisplayFrame *frame, uint32_t *waitTicks);
/* Pin a half-resolution ARGB snapshot or full-size NV12 capture before
 * acknowledging its command. The driver releases it on physical retirement. */
bool displayBind(unsigned slot, FrameHandle image);
bool displayQueue(const DisplayFrame *frame, uint32_t *waitTicks,
                  void (*ready)(unsigned slot, uint32_t now));
