#pragma once
#include "ai.h"
#include "transform.h"
#include "geometry.h"

enum VisionTask {
    SEGMENTATION = 6, YOLO, FACES, CLASSIFY, POSE, TRACKING, DEPTH, POSE6D, SCENE_COUNT
};

typedef struct {
    const char *title;
    uint16_t width, height, outWidth, outHeight;
    bool floatInput, floatOutput, twoOutputs;
} VisionModel;

static inline bool inferenceScene(unsigned scene)
{
    return scene >= SEGMENTATION && scene < SCENE_COUNT;
}

static inline unsigned modelId(unsigned scene) { return scene == TRACKING ? YOLO : scene; }

static inline const VisionModel *visionModel(unsigned scene)
{
    static const VisionModel registry[] = {
        [SEGMENTATION] = {"DeepLabV3 Lite",512,512,128,128,false,false,false},
        [YOLO] = {"YOLOX Nano",416,416,5,200,false,true,true},
        [FACES] = {"YOLOX Tiny / Faces",416,416,5,200,false,true,true},
        [CLASSIFY] = {"RegNetX / ImageNet",224,224,1000,1,false,true,false},
        [POSE] = {"Human pose",640,640,57,200,true,true,false},
        [TRACKING] = {"YOLOX / Tracking",416,416,5,200,false,true,true},
        [DEPTH] = {"FastDepth",224,224,224,224,true,true,false},
        [POSE6D] = {"6D object pose",640,480,15,200,true,true,false},
    };
    return &registry[inferenceScene(scene) ? scene : SEGMENTATION];
}

/* TI's detector inputs are aligned to the upper-left corner. Padding is
 * exclusively on the right/bottom. DeepLab and depth stretch the field. */
static inline ImageTransform visionTransform(unsigned scene)
{
    const VisionModel *m = visionModel(scene);
    ImageTransform t = {0,0,WIDTH,HEIGHT,m->width,m->height};
    if (scene == CLASSIFY) {
        unsigned crop = (WIDTH < HEIGHT ? WIDTH : HEIGHT)*m->width/256;
        t.width = t.height = crop;
        t.left = (WIDTH-crop)/2;
        t.top = (HEIGHT-crop)/2;
    } else if (scene != SEGMENTATION && scene != DEPTH) {
        if (WIDTH*m->height > HEIGHT*m->width) t.activeHeight = HEIGHT*m->width/WIDTH;
        else t.activeWidth = WIDTH*m->height/HEIGHT;
    }
    return t;
}

enum { JOINTS = 17, MAX_PEOPLE = 6, TRAIL = 12, OBJECT_CLASSES = 21 };
typedef struct { uint16_t x,y,score; } Joint;
typedef struct { uint16_t id,score; } Prediction;
typedef struct {
    uint32_t id,ageMs;
    int32_t vx,vy;
    uint16_t x[TRAIL],y[TRAIL],count;
} Trail;
typedef struct {
    float rotation[9],translation[3];
    int16_t points[12][2]; /* eight corners, origin, XYZ */
} ObjectPose;
typedef struct {
    uint32_t scene;
    union {
        uint16_t maskCounts[AI_CLASSES];
        struct { Prediction rank[TOP_CLASSES]; uint16_t history[48],samples; };
        struct { Joint joints[MAX_PEOPLE][JOINTS]; uint16_t elbow, reps; Trail wrist; };
        struct { Trail trails[MAX_BOXES]; uint32_t left,right,line; };
        struct { uint32_t near100,far100,center100; };
        struct { ObjectPose objects[MAX_PEOPLE]; uint32_t jitter100; };
    };
} VisionResult;

/* WKUP owns controls; DSP publishes results with the corresponding preview.
 * Zero-initialized controls enable overlays and use model-specific defaults. */
typedef struct {
    volatile uint32_t fullscreen,frozen,hide,pixelate,line,palette,contours;
    volatile uint32_t fx,fy,cx,cy,lensGeneration;
} VisionControls;

static inline uint32_t depthColor(unsigned level, unsigned palette)
{
    if (level > 255) level = 255;
    if (palette) return 0xff000000U | level*0x010101U;
    static const uint32_t ramp[] = {0xfff64b31,0xffffbf35,0xff62e799,0xff287ce3,0xff291359};
    unsigned i = level/64, k = level%64;
    uint32_t color = 0xff000000;
    for (unsigned s = 0; s <= 16; s += 8)
        color |= (((ramp[i]>>s&255)*(64-k)+(ramp[i+1]>>s&255)*k)/64)<<s;
    return color;
}
