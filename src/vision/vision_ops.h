#pragma once
#include "vision.h"
#include "detect.h"
#include "segment.h"
#include <math.h>

/* Golden values from TI's reference flow. Keep tolerances local to the
 * decoded quantity; the PC tests also compare the complete output tensors. */
static inline bool referenceMatch(unsigned scene, const float *v)
{
    if (scene == CLASSIFY) {
        unsigned best = 0;
        for (unsigned i = 1; i < 1000; ++i) if (v[i] > v[best]) best = i;
        return best == 386 && fabsf(v[best]-22.936f) < 0.25f;
    }
    if (scene == FACES)
        return fabsf(v[0]-296) < 2 && fabsf(v[4]-0.43f) < 0.03f && fabsf(v[5]-176) < 2;
    if (scene == POSE)
        return fabsf(v[6]-174) < 2 && fabsf(v[7]-266) < 2 && v[8] > 0.5f;
    if (scene == POSE6D)
        return v[5] == 1 && v[4] > 0.9f && fabsf(v[14]-1170) < 10 && fabsf(v[6]+0.332f) < 0.02f;
    return scene == DEPTH && fabsf(v[0]-2.453f) < 0.05f && fabsf(v[25200]-3.212f) < 0.05f;
}

/* Model coordinates are in the upper-left of the padded tensor. Only the
 * classifier sees a center crop. Depth covers the entire camera view. */
static inline bool prepareVision(unsigned scene, void *dst, const uint8_t *src, FrameInfo f)
{
    if (!dst || !src || !inferenceScene(scene) || f.format != NV12 ||
        f.width != WIDTH || f.height != HEIGHT || !frameBytes(f))
        return false;
    if (scene == SEGMENTATION) return prepareInput(dst,src,f);
    if (scene == YOLO || scene == FACES || scene == TRACKING) return prepareYolo(dst,src,f);
    const VisionModel *m = visionModel(scene);
    unsigned w = m->width, plane = w*m->height;
    bool crop = scene == CLASSIFY, depth = scene == DEPTH;
    ImageTransform t = visionTransform(scene);
    unsigned h = t.activeHeight;
    if (!h || t.activeWidth != w || w > 640 || h > m->height) return false;
    uint8_t *bytes = dst;
    float *floats = dst;
    /* Avoid interleaving writes to three planes mapping to the same L1D
     * sets. Reuse the sampling coordinates and stream contiguous rows. */
    uint16_t columns[640];
    uint8_t channels[3][640] __attribute__((aligned(128)));
    for (unsigned x = 0; x < w; ++x)
        columns[x] = t.left+imageSample(x,t.width,w);
    for (unsigned y = 0; y < h; ++y) {
        unsigned sy = t.top+imageSample(y,t.height,h);
        const uint8_t *row = src+sy*f.stride, *uv = src+(HEIGHT+sy/2)*f.stride;
        for (unsigned x = 0; x < w; ++x) {
            unsigned sx = columns[x];
            uint32_t rgb = yuvToRgb(row[sx],uv[sx&~1U],uv[sx|1U]);
            channels[0][x] = rgb;
            channels[1][x] = rgb>>8;
            channels[2][x] = rgb>>16;
        }
        for (unsigned c = 0; c < 3; ++c) {
            unsigned pos = c*plane+y*w;
            const uint8_t *channel = channels[depth ? 2-c : c];
            if (crop) memcpy(bytes+pos,channel,w);
            else if (depth)
                for (unsigned x = 0; x < w; ++x) floats[pos+x] = channel[x]*(1.0f/255.0f);
            else
                for (unsigned x = 0; x < w; ++x) floats[pos+x] = channel[x];
        }
    }
    for (unsigned c = 0; c < 3; ++c)
        for (unsigned i = w*h; i < plane; ++i) floats[c*plane+i] = 114;
    return true;
}

static inline bool classify(const float *logits, Prediction *rank)
{
    unsigned ids[TOP_CLASSES], count = 0;
    for (unsigned i = 0; i < 1000; ++i) {
        if (!isfinite(logits[i])) return false;
        unsigned j = count;
        while (j && logits[ids[j-1]] < logits[i]) {
            if (j < TOP_CLASSES) ids[j] = ids[j-1];
            --j;
        }
        if (j < TOP_CLASSES) ids[j] = i;
        if (count < TOP_CLASSES) ++count;
    }
    float total = 0, peak = logits[ids[0]];
    for (unsigned i = 0; i < 1000; ++i) total += expf(logits[i]-peak);
    for (unsigned i = 0; i < TOP_CLASSES; ++i)
        rank[i] = (Prediction){ids[i],(uint16_t)(0.5f+FULL_SCORE*expf(logits[ids[i]]-peak)/total)};
    return true;
}

typedef struct {
    Trail trail;
    Detection box;
    uint32_t stamp,missed;
    int side;
} Track;
typedef struct {
    Track tracks[MAX_BOXES];
    uint32_t next,left,right,line;
} Tracker;

/* Greedy, class-gated association in decreasing confidence order. A track
 * survives short gaps. A dead band prevents counting jitter on the line. */
static inline void track(Tracker *t, YoloOverlay *o, VisionResult *r, unsigned threshold,
                         unsigned line, uint32_t stamp, uint32_t hz)
{
    if (!line) line = 50;
    if (line != t->line) {
        memset(t,0,sizeof(*t));
        t->line = line;
    }
    int boundary = WIDTH*line/100;
    for (unsigned i = 0; i < MAX_BOXES; ++i) {
        Track *a = &t->tracks[i];
        if (++a->missed > 6 || stamp-a->stamp > hz/2) a->trail.id = 0;
    }
    o->count = visibleBoxes(o,threshold);
    for (unsigned i = 0; i < o->count; ++i) {
        Detection b = o->boxes[i];
        int x = (b.left+b.right)/2, y = (b.top+b.bottom)/2;
        Track *best = NULL, *freeSlot = NULL;
        float least = 1.0f;
        for (unsigned j = 0; j < MAX_BOXES; ++j) {
            Track *a = &t->tracks[j];
            if (!a->trail.id) { freeSlot = a; continue; }
            if (!a->missed || a->box.category != b.category) continue;
            float dt = (float)(stamp-a->stamp)/hz;
            float dx = x-a->trail.x[0]-a->trail.vx*dt;
            float dy = y-a->trail.y[0]-a->trail.vy*dt;
            float w = 36+(b.right-b.left+a->box.right-a->box.left)*0.35f;
            float h = 36+(b.bottom-b.top+a->box.bottom-a->box.top)*0.35f;
            float distance = dx*dx/(w*w)+dy*dy/(h*h);
            if (distance < least) { best = a; least = distance; }
        }
        if (!best) {
            if (!freeSlot) continue;
            best = freeSlot;
            *best = (Track){0};
            best->trail.id = ++t->next;
        }
        Trail *p = &best->trail;
        unsigned elapsed = (uint64_t)(stamp-best->stamp)*1000/hz;
        if (p->count && elapsed) {
            p->ageMs += elapsed;
            p->vx = (p->vx+1000*(x-p->x[0])/(int)elapsed)/2;
            p->vy = (p->vy+1000*(y-p->y[0])/(int)elapsed)/2;
        }
        int side = x < boundary-8 ? -1 : x > boundary+8 ? 1 : 0;
        if (side && best->side && side != best->side) {
            if (side > 0) ++t->right;
            else ++t->left;
        }
        if (side) best->side = side;
        best->box = b;
        best->stamp = stamp;
        best->missed = 0;
        if (p->count < TRAIL) ++p->count;
        for (unsigned k = p->count-1; k; --k) {
            p->x[k] = p->x[k-1];
            p->y[k] = p->y[k-1];
        }
        p->x[0] = x;
        p->y[0] = y;
        r->trails[i] = *p;
    }
    r->left = t->left;
    r->right = t->right;
    r->line = boundary;
}

static inline void mosaic(uint32_t *image, const YoloOverlay *o, unsigned threshold)
{
    unsigned n = visibleBoxes(o,threshold);
    for (unsigned i = 0; i < n; ++i) {
        Detection b = o->boxes[i];
        for (unsigned y = b.top/2; y <= b.bottom/2; y += 16)
            for (unsigned x = b.left/2; x <= b.right/2; x += 16) {
                uint32_t color = image[y*(WIDTH/2)+x];
                for (unsigned j = y; j < y+16 && j <= b.bottom/2; ++j)
                    for (unsigned k = x; k < x+16 && k <= b.right/2; ++k)
                        image[j*(WIDTH/2)+k] = color;
            }
    }
}

static inline unsigned jointAngle(Joint a, Joint b, Joint c)
{
    if (a.score < 2500 || b.score < 2500 || c.score < 2500) return 0;
    float x = a.x-b.x, y = a.y-b.y, u = c.x-b.x, v = c.y-b.y;
    if (x*x+y*y < 16 || u*u+v*v < 16) return 0;
    return (unsigned)(atan2f(fabsf(x*v-y*u),x*u+y*v)*57.29578f+0.5f);
}

/* YCB-V model extents in mm, from BOP ycbv/models/models_info.json.
 * The detector predicts two columns of R and translation in its training
 * camera. Project in that coordinate system; convert translation to the
 * live intrinsics when supplied (640x360, before bottom padding). */
static inline bool projectObject(ObjectPose *out, const float *v, unsigned id, const VisionControls *ctrl)
{
    static const uint16_t size[OBJECT_CLASSES][3] = {
        {102,102,140},{72,164,213},{50,94,176},{68,68,102},{97,67,191},{86,86,34},
        {138,129,39},{89,101,30},{102,60,84},{109,178,37},{149,145,243},{102,68,251},
        {161,161,55},{117,93,81},{184,187,57},{104,104,206},{96,202,16},{21,121,19},
        {120,171,39},{210,164,36},{53,78,51}
    };
    if (id >= OBJECT_CLASSES || !(v[8] > 1 && v[8] < 100000)) return false;
    for (unsigned i = 0; i < 8; ++i)
        if (!isfinite(v[i]) || fabsf(v[i]) > (i < 6 ? 1.1f : 100000.0f)) return false;
    float *r = out->rotation;
    /* Re-orthogonalize the network's two predicted basis vectors. Small
     * quantization errors otherwise shear the cuboid, especially up close. */
    float norm = sqrtf(v[0]*v[0]+v[1]*v[1]+v[2]*v[2]);
    if (norm < 0.5f) return false;
    for (unsigned i = 0; i < 3; ++i) r[i] = v[i]/norm;
    float dot = r[0]*v[3]+r[1]*v[4]+r[2]*v[5];
    for (unsigned i = 0; i < 3; ++i) r[3+i] = v[3+i]-dot*r[i];
    norm = sqrtf(r[3]*r[3]+r[4]*r[4]+r[5]*r[5]);
    if (norm < 0.5f) return false;
    for (unsigned i = 3; i < 6; ++i) r[i] /= norm;
    for (unsigned i = 0; i < 3; ++i) {
        unsigned j = (i+1)%3, k = (i+2)%3;
        r[6+i] = r[j]*r[3+k]-r[k]*r[3+j];
    }
    ImageTransform map = visionTransform(POSE6D);
    float fx = 1066.778f, fy = 1067.487f, cx = 312.987f, cy = 241.311f;
    float u = fx*v[6]/v[8]+cx, w = fy*v[7]/v[8]+cy;
    float *t = out->translation;
    t[2] = v[8];
    uint32_t generation = ctrl->lensGeneration;
    sharedFence();
    unsigned lx = ctrl->fx, ly = ctrl->fy, ox = ctrl->cx, oy = ctrl->cy;
    sharedFence();
    if (!(generation&1) && generation == ctrl->lensGeneration && lx && ly) {
        t[2] *= lx/fx;
        fx = lx; fy = ly; cx = ox; cy = oy;
    }
    t[0] = (u-cx)*t[2]/fx;
    t[1] = (w-cy)*t[2]/fy;
    for (unsigned i = 0; i < 12; ++i) {
        float p[3] = {t[0],t[1],t[2]};
        for (unsigned a = 0; a < 3; ++a) {
            float d = i < 8 ? size[id][a]*((i & (1U<<a)) ? 0.5f : -0.5f) : i == 9+a ? 60 : 0;
            for (unsigned j = 0; j < 3; ++j) p[j] += d*r[3*a+j];
        }
        if (p[2] < 1) return false;
        float x = imageSourceX(map,fx*p[0]/p[2]+cx);
        float y = imageSourceY(map,fy*p[1]/p[2]+cy);
        if (fabsf(x) > 8000 || fabsf(y) > 8000) return false;
        out->points[i][0] = x;
        out->points[i][1] = y;
    }
    return true;
}

/* TIDL already performs NMS. Rows contain xyxy, score, class, then
 * either 17 (x,y,confidence) triples or the nine pose coefficients. */
static inline void decodePose(const float *rows, YoloOverlay *o, VisionResult *r, const VisionControls *ctrl)
{
    bool human = r->scene == POSE;
    ImageTransform map = visionTransform(r->scene);
    unsigned stride = human ? 57 : 15;
    for (unsigned i = 0; i < YOLO_ROWS; ++i) {
        const float *p = rows+i*stride;
        if (!(p[4] >= 0.01f && p[4] <= 1 && p[5] >= 0 && p[5] < (human ? 1 : OBJECT_CLASSES) &&
              p[5] == (unsigned)p[5] && p[0] < p[2] && p[1] < p[3] &&
              p[0] < map.activeWidth && p[1] < map.activeHeight && p[2] > 0 && p[3] > 0)) continue;
        Detection b = {p[0] <= 0 ? 0 : imageSourceX(map,p[0]),
                       p[1] <= 0 ? 0 : imageSourceY(map,p[1]),
                       p[2] >= map.activeWidth ? WIDTH-1 : imageSourceX(map,p[2]),
                       p[3] >= map.activeHeight ? HEIGHT-1 : imageSourceY(map,p[3]),
                       p[5],p[4]*FULL_SCORE};
        if (b.left >= b.right || b.top >= b.bottom) continue;
        unsigned j = o->count;
        if (j == MAX_PEOPLE && b.score <= o->boxes[j-1].score) continue;
        ObjectPose object;
        if (!human && !projectObject(&object,p+6,b.category,ctrl)) continue;
        while (j && o->boxes[j-1].score < b.score) {
            if (j < MAX_PEOPLE) {
                o->boxes[j] = o->boxes[j-1];
                if (human) memcpy(r->joints[j],r->joints[j-1],sizeof(r->joints[j]));
                else r->objects[j] = r->objects[j-1];
            }
            --j;
        }
        o->boxes[j] = b;
        if (o->count < MAX_PEOPLE) ++o->count;
        if (!human) r->objects[j] = object;
        else for (unsigned k = 0; k < JOINTS; ++k) {
            const float *q = p+6+k*3;
            r->joints[j][k] = q[0]>=0 && q[0]<map.activeWidth && q[1]>=0 &&
                q[1]<map.activeHeight && q[2]>=0 && q[2]<=1 ?
                (Joint){imageSourceX(map,q[0]),imageSourceY(map,q[1]),q[2]*FULL_SCORE} : (Joint){0};
        }
    }
}

static inline bool drawDepth(uint32_t *pixels, const float *data, VisionResult *r, const VisionControls *ctrl)
{
    enum { N = 224 };
    float lo = 10000, hi = 0;
    for (unsigned i = 0; i < N*N; ++i) {
        if (!(data[i] >= 0 && data[i] < 10000)) return false;
        if (data[i] < lo) lo = data[i];
        if (data[i] > hi) hi = data[i];
    }
    r->near100 = lo*100;
    r->far100 = hi*100;
    r->center100 = data[N/2*N+N/2]*100;
    float scale = hi > lo ? 255/(hi-lo) : 0;
    uint32_t row[N], colors[256];
    unsigned palette = ctrl->palette, contours = ctrl->contours;
    for (unsigned k = 0; k < 256; ++k) colors[k] = depthColor(k,palette);
    for (unsigned y = 0; y < N; ++y) {
        unsigned prev = 0;
        for (unsigned x = 0; x < N; ++x) {
            unsigned k = (unsigned)((data[y*N+x]-lo)*scale);
            unsigned up = y ? (unsigned)((data[(y-1)*N+x]-lo)*scale) : k;
            row[x] = contours && ((x && prev/32 != k/32) || up/32 != k/32) ? 0xffffffff : colors[k];
            prev = k;
        }
        for (unsigned j = y*(HEIGHT/2)/N; j < (y+1)*(HEIGHT/2)/N; ++j)
            for (unsigned x = 0; x < WIDTH/2; ++x) *pixels++ = row[x*N/(WIDTH/2)];
    }
    return true;
}
