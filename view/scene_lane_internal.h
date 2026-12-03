#ifndef MELD_VIEW_SCENE_LANE_INTERNAL_H
#define MELD_VIEW_SCENE_LANE_INTERNAL_H

#include "view/scene_lane.h"

/**
 * Internal state for a per-scene MeldSceneLane.
 *
 * MeldView *view          - borrowed target MeldView owning the 3-slot SceneImageRing
 * vthread worker          - owned VTHREAD_ROLE_MELD CPU+GPU lane
 * Timer timer             - owned vexspoke refresh-rate Timer (thread + Clock)
 * MeldSceneTickFn onTick  - optional per-tick scene update callback
 * any tickUserdata        - borrowed caller context for onTick
 */
struct MeldSceneLaneData {
    MeldView *view;
    vthread worker;
    Timer timer;
    MeldSceneTickFn onTick;
    any tickUserdata;
};

#endif
