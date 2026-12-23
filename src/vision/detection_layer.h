#pragma once
#include "ai.h"
#include <itidl_ti.h>

/* The model normally drops detections below 30%. Change the working copy
 * before TIDL initializes NMS, keeping the signed SD contents immutable. */
static inline bool configureDetections(sTIDL_Network_t *net)
{
    if (net->numLayers <= 0 || net->numLayers > TIDL_NUM_MAX_LAYERS) return false;
    for (int i = 0; i < net->numLayers; ++i) {
        if (net->TIDLLayers[i].layerType != TIDL_DetectionOutputLayer) continue;
        net->TIDLLayers[i].layerParams.detectOutParams.confThreshold = MODEL_PERCENT/100.0f;
        return true;
    }
    return false;
}
